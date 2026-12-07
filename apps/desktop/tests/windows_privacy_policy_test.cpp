#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "privacy_win_policy.h"

namespace {

std::filesystem::path FindRepoRoot() {
  std::filesystem::path current = std::filesystem::current_path();
  while (!current.empty()) {
    if (std::filesystem::exists(current / "xmake.lua") &&
        std::filesystem::exists(
            current /
            "apps/desktop/src/platform/windows/privacy/privacy_backend_win.cpp")) {
      return current;
    }
    const auto parent = current.parent_path();
    if (parent == current) break;
    current = parent;
  }
  return {};
}

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return {};
  }
  std::ostringstream stream;
  stream << file.rdbuf();
  return stream.str();
}

bool ExpectTrue(const char* name, bool value) {
  if (value) {
    return true;
  }
  std::cerr << name << " expected true\n";
  return false;
}

bool ExpectContains(const char* name, const std::string& value,
                    const std::string& expected) {
  if (value.find(expected) != std::string::npos) {
    return true;
  }
  std::cerr << name << " missing expected text: " << expected << "\n";
  return false;
}

}  // namespace

int main() {
  bool ok = true;

  // ZBID_ABOVELOCK_UX (18) sits above bands 0..17; windows in those lower
  // bands (taskbar, IME, UIAccess, shell flyouts) cannot occlude band 18.
  for (uint32_t band = 0; band < crossdesk::kPrivacyHighBand; ++band) {
    ok &= ExpectTrue(
        "high-band cover ignores lower bands",
        crossdesk::ShouldIgnoreOverlapBand(crossdesk::kPrivacyHighBand, band));
  }
  ok &= ExpectTrue(
      "high-band cover checks same band",
      !crossdesk::ShouldIgnoreOverlapBand(crossdesk::kPrivacyHighBand, 18));
  ok &= ExpectTrue(
      "high-band cover checks higher bands",
      !crossdesk::ShouldIgnoreOverlapBand(crossdesk::kPrivacyHighBand, 19));

  // Non-high-band covers still treat bands >= 2 as potential obstructions.
  ok &= ExpectTrue("standard cover ignores desktop bands",
                   crossdesk::ShouldIgnoreOverlapBand(1, 0) &&
                       crossdesk::ShouldIgnoreOverlapBand(1, 1));
  ok &= ExpectTrue("standard cover checks elevated bands",
                   !crossdesk::ShouldIgnoreOverlapBand(1, 2));

  // Exclusive D3D fullscreen only blocks privacy when explicitly reported.
  constexpr int kQunsD3dFullscreen = 3;
  constexpr int kQunsAcceptsNotifications = 5;
  ok &= ExpectTrue("failed notification query does not block privacy",
                   !crossdesk::IsExclusiveD3dFullscreen(
                       false, kQunsD3dFullscreen, kQunsD3dFullscreen));
  ok &= ExpectTrue("non-fullscreen state does not block privacy",
                   !crossdesk::IsExclusiveD3dFullscreen(
                       true, kQunsAcceptsNotifications, kQunsD3dFullscreen));
  ok &= ExpectTrue("explicit D3D fullscreen blocks privacy",
                   crossdesk::IsExclusiveD3dFullscreen(
                       true, kQunsD3dFullscreen, kQunsD3dFullscreen));

  // RegisterHotKey failure is fatal only when no fallback unlock path exists.
  ok &= ExpectTrue("hotkey failure tolerated when input hook is active",
                   !crossdesk::IsHotkeyRegistrationFatal(true, true));
  ok &= ExpectTrue("hotkey failure tolerated when local unlock is disabled",
                   !crossdesk::IsHotkeyRegistrationFatal(false, false));
  ok &= ExpectTrue("hotkey failure is fatal when local unlock needs RegisterHotKey",
                   crossdesk::IsHotkeyRegistrationFatal(false, true));

  const std::filesystem::path repo_root = FindRepoRoot();
  if (repo_root.empty()) {
    std::cerr << "failed to locate repository root\n";
    return 1;
  }

  const std::string backend = ReadFile(
      repo_root /
      "apps/desktop/src/platform/windows/privacy/privacy_backend_win.cpp");
  const std::string renderer = ReadFile(
      repo_root /
      "apps/desktop/src/platform/windows/privacy/band_module/"
      "privacy_cover_renderer.cpp");

  ok &= ExpectContains("privacy_backend_win.cpp", backend,
                       "Standard topmost privacy screen available");
  ok &= ExpectContains("privacy_backend_win.cpp", backend,
                       "PrivacyCoverMode::standard_topmost");
  ok &= ExpectContains("privacy_backend_win.cpp", backend,
                       "ShouldIgnoreOverlapBand(kPrivacyWindowBand");
  ok &= ExpectContains("privacy_backend_win.cpp", backend,
                       "IsExclusiveD3dFullscreen(");
  ok &= ExpectContains("privacy_backend_win.cpp", backend,
                       "IsHotkeyRegistrationFatal(");
  ok &= ExpectContains("privacy_cover_renderer.cpp", renderer, "IDI_ICON1");

  return ok ? 0 : 1;
}
