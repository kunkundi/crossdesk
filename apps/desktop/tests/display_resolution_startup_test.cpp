#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "display_resolution_state.h"

namespace {

std::filesystem::path FindRepoRoot() {
  std::filesystem::path current = std::filesystem::current_path();
  while (!current.empty()) {
    if (std::filesystem::exists(current / "xmake.lua") &&
        std::filesystem::exists(
            current / "apps/desktop/src/gui/runtime/display_resolution_runtime.cpp")) {
      return current;
    }
    const auto parent = current.parent_path();
    if (parent == current) break;
    current = parent;
  }
  return {};
}

std::string ReadFile(const std::filesystem::path &path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return {};
  }

  std::ostringstream stream;
  stream << file.rdbuf();
  std::string contents = stream.str();
  contents.erase(std::remove(contents.begin(), contents.end(), '\r'),
                 contents.end());
  return contents;
}

bool ExpectTrue(const char *name, bool value) {
  if (value) return true;
  std::cerr << name << " expected true\n";
  return false;
}

bool ExpectContains(const char *name, const std::string &value,
                    const std::string &expected) {
  if (value.find(expected) != std::string::npos) return true;
  std::cerr << name << " missing expected text: " << expected << "\n";
  return false;
}

bool TestDisplayResolutionStartupState() {
  bool ok = true;

  // 1. Unlocked flow: wait up to deadline before Receive(), apply once, clear.
  crossdesk::DisplayResolutionStartup unlocked;
  unlocked.Begin(1000);
  ok &= ExpectTrue("unlocked capture waits before metadata",
                   !unlocked.Ready(1500, true));
  ok &= ExpectTrue("unlocked capture releases after deadline",
                   unlocked.Ready(3000, true));
  unlocked.Receive({{"disp1", {1920, 1080}, std::nullopt}});
  ok &= ExpectTrue("unlocked needs apply after receive",
                   unlocked.NeedsApply(true));
  unlocked.MarkApplied();
  ok &= ExpectTrue("unlocked ready after mark applied",
                   unlocked.Ready(1600, true));
  ok &= ExpectTrue("unlocked no longer needs apply",
                   !unlocked.NeedsApply(true));
  ok &= ExpectTrue("unlocked cleared preferences", unlocked.preferences.empty());

  // 2. Locked connect flow: never block lock-screen capture, defer preferences
  // without dropping them, then apply once the user desktop becomes active.
  crossdesk::DisplayResolutionStartup locked;
  locked.Begin(1000);
  ok &= ExpectTrue("locked capture never blocks before metadata",
                   locked.Ready(1100, false));
  locked.Receive({{"disp1", {1280, 720}, std::nullopt},
                  {"disp2", {1920, 1080}, std::nullopt}});
  ok &= ExpectTrue("locked capture never blocks with pending metadata",
                   locked.Ready(1100, false));
  ok &= ExpectTrue("locked initially needs defer pass",
                   locked.NeedsApply(false));
  locked.Defer();
  ok &= ExpectTrue("locked does not spin while still locked",
                   !locked.NeedsApply(false));
  ok &= ExpectTrue("locked remains capture-ready after defer",
                   locked.Ready(1100, false));
  ok &= ExpectTrue("unlocked remains capture-ready while deferred",
                   locked.Ready(1100, true));
  ok &= ExpectTrue("deferred preferences preserved",
                   locked.preferences.size() == 2);
  ok &= ExpectTrue("unlock wakes deferred application",
                   locked.NeedsApply(true));

  // 3. Manual resolution change cancels only that display's deferred preference.
  locked.CancelDisplay("disp1");
  ok &= ExpectTrue("cancelled display removed from deferred preferences",
                   locked.preferences.size() == 1 &&
                       locked.preferences[0].display_key == "disp2");
  ok &= ExpectTrue("remaining display still needs apply on unlock",
                   locked.NeedsApply(true));
  locked.CancelDisplay("disp2");
  ok &= ExpectTrue("cancelling final display marks startup applied",
                   locked.applied && !locked.NeedsApply(true));

  // 4. Post-unlock empty display list retries until grace window expires.
  crossdesk::DisplayResolutionStartup transient;
  transient.Begin(1000);
  transient.Receive({{"disp1", {1600, 900}, std::nullopt}});
  ok &= ExpectTrue("grace retries at start",
                   transient.DeferUntilDisplaysReady(2000, 5000));
  ok &= ExpectTrue("grace retries before deadline",
                   transient.DeferUntilDisplaysReady(6999, 5000));
  ok &= ExpectTrue("grace expires at deadline",
                   !transient.DeferUntilDisplaysReady(7000, 5000));
  return ok;
}

}  // namespace

int main() {
  bool ok = TestDisplayResolutionStartupState();

  const std::filesystem::path repo_root = FindRepoRoot();
  if (repo_root.empty()) {
    std::cerr << "failed to locate repository root\n";
    return 1;
  }

  const std::string resolution_runtime =
      ReadFile(repo_root / "apps/desktop/src/gui/runtime/display_resolution_runtime.cpp");
  const std::string screen_capturer =
      ReadFile(repo_root / "apps/desktop/src/platform/windows/screen_capturer/screen_capturer_win.cpp");
  const std::string power =
      ReadFile(repo_root / "apps/desktop/src/gui/features/devices/screen_sharing_power.cpp");
  const std::string service_host =
      ReadFile(repo_root / "apps/desktop/src/platform/windows/service/service_host.cpp");
  const std::string session_helper =
      ReadFile(repo_root / "apps/desktop/src/platform/windows/service/session_helper_main.cpp");

  ok &= ExpectContains("display_resolution_runtime.cpp", resolution_runtime,
                       "HostUserDesktopActive()");
  ok &= ExpectContains("display_resolution_runtime.cpp", resolution_runtime,
                       "found->second.state.CancelDisplay(change.display_key)");
  ok &= ExpectContains("display_resolution_runtime.cpp", resolution_runtime,
                       "found->second.state.Defer()");
  ok &= ExpectContains("display_resolution_runtime.cpp", resolution_runtime,
                       "found->second.state.DeferUntilDisplaysReady(SDL_GetTicks())");
  ok &= ExpectContains("display_resolution_runtime.cpp", resolution_runtime,
                       "found->second.state.MarkApplied()");
  ok &= ExpectContains("screen_capturer_win.cpp", screen_capturer,
                       "StartCrossDeskService()");
  ok &= ExpectContains("screen_capturer_win.cpp", screen_capturer,
                       "WakeCrossDeskDisplay(500)");
  ok &= ExpectContains("screen_capturer_win.cpp", screen_capturer,
                       "RefreshLockedCaptureBounds()");
  ok &= ExpectContains("screen_sharing_power.cpp", power,
                       "ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED");
  ok &= ExpectContains("screen_sharing_power.cpp", power,
                       "IsCurrentSessionUserDesktopActive()");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "kCrossDeskSecureInputWakeDisplayCommand");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "WakeSecureDesktopDisplay");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "WakeActiveDisplayOnBoundDesktop");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "ParseSecureInputWakeDisplayCommand");

  return ok ? 0 : 1;
}
