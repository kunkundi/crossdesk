#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>

#include "common/private_file.h"

#include "features/settings/remote_resolution_store.h"
#include "runtime/display_resolution_state.h"
#include "runtime/privacy_display_fit.h"
#include "runtime/privacy_session_policy.h"
#ifdef _WIN32
#include "platform/windows/virtual_display/usbmmidd_mode_registration.h"
#endif

using namespace crossdesk;

int main(int argc, char** argv) {
#ifdef _WIN32
  // The child exits without destructors to reproduce an interrupted helper.
  if (argc == 3 && std::string(argv[1]) == "--abandon-slot") {
    const std::string suffix(argv[2]);
    if (suffix.empty() || suffix.find_first_not_of("0123456789") != std::string::npos) return 1;
    const auto path = std::wstring(L"Software\\CrossDeskFitTest-") +
                      std::wstring(suffix.begin(), suffix.end());
    UsbmmiddModeRegistration abandoned;
    const bool ok = abandoned.Prepare(HKEY_CURRENT_USER, path.c_str(), {2560,1664}, (path + L"-State").c_str());
    std::_Exit(ok ? 0 : 1);
  }
#endif
  int failed = 0;
  const auto check = [&](bool ok, const char* message) {
    if (!ok) { std::cerr << message << '\n'; ++failed; }
  };
  const std::vector<DisplayResolution> modes{{2560, 1440}, {1920, 1200}, {1440, 900}};
  check(MatchPrivacyDisplayMode(modes, {2560, 1600}) == DisplayResolution{1920, 1200},
        "16:10 fallback must keep the aspect before the pixel count");
  check(MatchPrivacyDisplayMode(modes, {2560, 1440}) == modes.front(), "exact external display");
  check(MatchPrivacyDisplayMode(modes, {2560, 1664}) == modes[1], "taller Retina viewport");
  check(!MatchPrivacyDisplayMode({{7680, 4320}, {0, 0}}, {1920, 1080}), "unsupported budget");
  check(PrivacyCreationTarget({2560, 1664}) == DisplayResolution{2560, 1664},
        "Retina monitor pixels survive creation");
  check(!ValidPrivacyFitMode({32768, 128}) && !ValidPrivacyFitMode({1, 2000}),
        "reject dimensions outside the driver's range before starting privacy");
  check(PrivacyCreationTarget({5120, 2880}) == DisplayResolution{3840, 2160},
        "retain monitor aspect inside the video budget");
  PrivacyFitDisplay follow;
  const ControllerDisplay laptop{1, {2560, 1600}}, external{2, {2560, 1440}};
  check(!follow.Ready("v", laptop, 0) && follow.Ready("v", laptop, 350), "initial monitor");
  check(!follow.Ready("v", laptop, 1000) && !follow.Ready("v", laptop, 2000),
        "fullscreen entry, fullscreen exit and resizing on the same monitor never rearm");
  check(!follow.Ready("v", external, 3000) && follow.Ready("v", external, 3350),
        "move to external screen");
  check(!follow.Ready("v", {2, {1920, 1080}}, 4000) && follow.Ready("v", {2, {1920, 1080}}, 4350),
        "the OS changed the external display mode");
  check(!follow.Ready("new-virtual-output", laptop, 5000) &&
         follow.Ready("new-virtual-output", laptop, 5350), "new virtual output");
  PrivacySessionPolicy peers;
  peers.SetDisplayTarget("A", laptop.pixels);
  peers.RememberSupport("A", true);
  check(peers.Connected("A", true) && peers.SoleDisplayTarget() == laptop.pixels,
        "early handshake delivers the target before automatic privacy starts");
  peers.Connected("B", false);
  peers.SetDisplayTarget("B", external.pixels);
  peers.SetSupported("B", true);
  check(!ValidDisplayResolution(peers.SoleDisplayTarget()), "multiple controllers suppress creation hint");
  peers.Disconnected("A");
  check(peers.SoleDisplayTarget() == external.pixels, "remaining controller owns its own hint");
  peers.Disconnected("B");
  peers.Connected("B", false);
  peers.SetSupported("B", true);
  check(!ValidDisplayResolution(peers.SoleDisplayTarget()), "a reconnect cannot inherit old pixels");
  DisplayResolutionState state;
  DisplayResolutionInfo display{0, "v", modes[0], modes};
  state.displays = {display};
  DisplayResolutionChange change{0, "v", modes[1], 0, false, true};
  check(!state.Begin(change, 0), "physical, borrowed, multi-controller or legacy target");
  state.displays[0].privacy_auto_fit = true;
  auto over_budget = display;
  over_budget.privacy_auto_fit = true;
  over_budget.modes.push_back({7680, 4320});
  check(!SupportsDisplayResolution(over_budget, {0, "v", {7680, 4320}, 0, false, true}),
        "host rejects an automatic mode above the stream budget");
  check(state.Begin(change, 10) && state.requested.privacy_auto_fit, "owned target");
  auto response = state.requested;
  response.accepted = true;
  display.current = modes[1];
  check(!state.Complete(response, {display}) && !state.failed && !state.pending,
        "auto acknowledgement must not be persisted as a fixed mode");
  change.privacy_auto_fit = false;
  change.resolution = modes[0];
  check(state.Begin(change, 20), "manual override on existing mode list");
  response = state.requested;
  response.accepted = true;
  display.current = modes[0];
  check(state.Complete(response, {display}).has_value(), "manual mode must still be remembered");

  change.resolution = modes[1];
  check(state.Begin(change, 100), "start another request");
  response = state.requested;
  response.accepted = true;
  state.Expire(10100);
  check(!state.Complete(response, {display}) && state.failed, "ignore timed out replies");

  namespace fs = std::filesystem;
  const auto directory = fs::temp_directory_path() / ("crossdesk-fit-test-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  if (fs::exists(directory)) return 1;
  private_file::EnsureDirectory(directory);
  const auto path = directory / "resolutions.json";
  private_file::Write(path, R"({"version":1,"devices":{"host":[{"display_key":"v","width":1280,"height":800},{"display_key":"physical","width":1920,"height":1080}]}})");
  RemoteResolutionStore store;
  check(store.Load(path) && !store.AutoFitPrivacyDisplay("host"), "v1 preference migration");
  check(!ValidDisplayResolution(store.PrivacyDisplayTarget("host", external.pixels)),
        "legacy physical choices cannot become a new virtual monitor target");
  check(store.SetAutoFitPrivacyDisplay("host", "v", true), "save automatic preference");
  RemoteResolutionStore reopened;
  check(reopened.Load(path) && reopened.AutoFitPrivacyDisplay("host") &&
        reopened.AutoFitPrivacyDisplay("other"), "new hosts follow their own monitor by default");
  const auto remaining = reopened.Get("host");
  check(remaining.size() == 1 && remaining.front().display_key == "physical",
        "do not replay virtual pixels or erase the physical display choice");
  check(reopened.SetAutoFitPrivacyDisplay("host", "v", false) &&
        store.Load(path) && !store.AutoFitPrivacyDisplay("host"), "manual override persists");
  check(store.Remember("host", {"v", {1920,1200}, {}}) && reopened.Load(path) &&
        reopened.PrivacyDisplayTarget("host", laptop.pixels) == DisplayResolution{1920,1200} &&
        reopened.PrivacyDisplayTarget("new host", external.pixels) == external.pixels,
        "new connections create at the last confirmed fixed choice or the current monitor");
  RemoteResolutionStore transient;
  check(!transient.SetAutoFitPrivacyDisplay("host", "v", true) &&
         transient.AutoFitPrivacyDisplay("host"), "use automatic mode when the cache is unavailable");
#ifdef _WIN32
  // Exercise the actual driver table operations in an isolated user registry key.
  const auto key_name = L"Software\\CrossDeskFitTest-" + std::to_wstring(GetCurrentProcessId());
  HKEY key = nullptr;
  DWORD disposition = 0;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, key_name.c_str(), 0, nullptr, REG_OPTION_VOLATILE,
                      KEY_ALL_ACCESS | KEY_WOW64_64KEY, nullptr, &key, &disposition) ||
      disposition != REG_CREATED_NEW_KEY) return 1;
  auto write = [&](int i, const std::wstring& value) {
    return RegSetValueExW(key, std::to_wstring(i).c_str(), 0, REG_SZ,
        reinterpret_cast<const BYTE*>(value.c_str()), DWORD((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
  };
  auto read = [&](int i) {
    wchar_t value[64]{};
    DWORD bytes = sizeof(value);
    RegGetValueW(key, nullptr, std::to_wstring(i).c_str(), RRF_RT_REG_SZ, nullptr, value, &bytes);
    return std::wstring(value);
  };
  UsbmmiddModeRegistration registration;
  const auto state_path = key_name + L"-State";
  auto prepare = [&](int w, int h) {
    return registration.Prepare(HKEY_CURRENT_USER, key_name.c_str(), {w, h}, state_path.c_str());
  };
  for (int i = 0; i < 9; ++i) check(write(i, L"1920,1080"), "populate existing mode");
  check(prepare(2560, 1600) && read(9) == L"2560,1600", "publish a non-default 16:10 mode before plug");
  registration.Reset();
  check(read(9).empty() && read(0) == L"1920,1080", "release only a newly created slot");
  check(prepare(1920,1080) && read(9).empty(), "reuse an already advertised mode");
  wchar_t executable[MAX_PATH]{};
  GetModuleFileNameW(nullptr, executable, MAX_PATH);
  auto command = L"\"" + std::wstring(executable) + L"\" --abandon-slot " + std::to_wstring(GetCurrentProcessId());
  STARTUPINFOW startup{sizeof(STARTUPINFOW)};
  PROCESS_INFORMATION child{};
  if (!CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                      nullptr, nullptr, &startup, &child)) return 1;
  DWORD code = 1;
  const bool finished = WaitForSingleObject(child.hProcess, 10000) == WAIT_OBJECT_0 &&
                        GetExitCodeProcess(child.hProcess, &code) && code == 0;
  CloseHandle(child.hProcess);
  CloseHandle(child.hThread);
  check(finished && read(9) == L"2560,1664", "interrupted helper leaves a recoverable slot");
  check(prepare(2560,1600) && read(9) == L"2560,1600", "next creation reclaims orphaned slot");
  registration.Reset();
  check(prepare(2560,1664) && write(9,L"1440,900"), "external owner edits the table");
  registration.Reset();
  check(read(9) == L"1440,900" && !prepare(2560,1664), "full table and edited slot preserved");
  bool custom = false;
  VirtualDisplayMode requested{};
  check(ParseVirtualDisplayPlugCommand(BuildVirtualDisplayPlugCommand({2560,1664}, true), &requested, &custom) &&
        custom && requested.width == 2560 && requested.height == 1664, "privacy helper IPC carries native mode");
  check(ParseVirtualDisplayPlugCommand(BuildVirtualDisplayPlugCommand({1920,1080}), &requested, &custom) &&
        !custom, "legacy headless plug leaves table alone");
  RegCloseKey(key);
  RegDeleteKeyExW(HKEY_CURRENT_USER, state_path.c_str(), KEY_WOW64_64KEY, 0);
  RegDeleteKeyExW(HKEY_CURRENT_USER, key_name.c_str(), KEY_WOW64_64KEY, 0);
#endif
  fs::remove(path);
  fs::remove(directory);
  return failed != 0;
}
