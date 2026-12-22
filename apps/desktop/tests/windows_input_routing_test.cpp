// Exercise the real Windows routing code with deterministic window and token
// queries. No desktop input is sent and no service is started.
#include <Windows.h>

#include <cstdlib>
#include <iostream>
#include <string_view>

#include "interactive_desktop.h"
#include "unattended_security.h"
#include "windows_input_injector.h"

namespace mock {
const HWND ordinary = reinterpret_cast<HWND>(1);
const HWND higher = reinterpret_cast<HWND>(2);
HWND foreground = ordinary;
HWND hit = nullptr;
bool switching = false;
bool change_on_open = false;
bool host_available = false;
bool target_available = false;
DWORD open_error = ERROR_INVALID_PARAMETER;
int probes = 0;
ULONGLONG now = 1000;
int samples = 0;
std::string_view last_reason;
std::string_view last_route;

void Record(const char*, const char*, const char* reason, const char* route,
            bool, const char*) {
  ++samples;
  last_reason = reason;
  last_route = route;
}

BOOL GuiInfo(DWORD, GUITHREADINFO* gui) {
  if (switching) {
    foreground = higher;
    switching = false;
  }
  gui->hwndActive = foreground;
  return TRUE;
}

DWORD WindowProcess(HWND window, DWORD* pid) {
  *pid = GetCurrentProcessId() + (window == higher ? 2 : 1);
  return 1;
}

HANDLE Open(DWORD, BOOL, DWORD pid) {
  ++probes;
  if (change_on_open) foreground = ordinary;
  if (!target_available) {
    SetLastError(open_error);
    return nullptr;
  }
  return pid == GetCurrentProcessId() + 2 ? higher : ordinary;
}

BOOL Token(HANDLE process, DWORD, HANDLE* token) {
  if (process == GetCurrentProcess() && !host_available) return FALSE;
  *token = process;
  return TRUE;
}

BOOL TokenInfo(HANDLE token, TOKEN_INFORMATION_CLASS, void* buffer, DWORD size,
               DWORD* bytes) {
  auto* label = static_cast<TOKEN_MANDATORY_LABEL*>(buffer);
  label->Label.Sid = label + 1;
  *bytes = size - sizeof(*label);
  return CreateWellKnownSid(token == higher ? WinSystemLabelSid : WinHighLabelSid,
                            nullptr, label->Label.Sid, bytes);
}

BOOL WINAPI Close(HANDLE) { return TRUE; }

void Expect(bool ok, const char* message) {
  if (!ok) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}
}  // namespace mock

#define _RD_LOG_H_
#define LOG_WARN(...) ((void)0)
#define LOG_INFO(...) mock::Record(__VA_ARGS__)
#define IsDefaultDesktopReceivingInput() true
#define IsLocalSystemProcess() false
#define IsAdministratorProcess() true
#define GetForegroundWindow() mock::foreground
#define GetGUIThreadInfo mock::GuiInfo
#define GetWindowThreadProcessId mock::WindowProcess
#define WindowFromPhysicalPoint(point) (mock::hit ? mock::hit : mock::foreground)
#define GetClassNameW(...) 0
#define GetTickCount64() mock::now
#define OpenProcess mock::Open
#define OpenProcessToken mock::Token
#define GetTokenInformation mock::TokenInfo
#define CloseHandle mock::Close
#define GetExitCodeProcess(handle, status) (*(status) = STILL_ACTIVE, TRUE)
#include "../src/platform/windows/input/windows_input_injector.cpp"

int main() {
  using namespace mock;
  using namespace crossdesk;
  const POINT point{};
  const auto move = [] {
    return ShouldTryUserDesktopInput(false, true, WindowsInputKind::mouse);
  };
  const auto click = [&] {
    return ShouldTryUserDesktopInput(false, true, WindowsInputKind::mouse, &point);
  };
  const auto key = [] { return ShouldTryUserDesktopInput(false, true); };

  foreground = higher;
  {
    ScopedUserDesktopInputThread input;
    Expect(move(), "an unknown target alone must not grant service input");
    input.LogResult("applied");
    Expect(samples == 1 && last_reason == "host_integrity_unknown" && last_route == "local",
           "log an unavailable host level separately from target failures");
  }
  host_available = true;
  target_available = true;
  ++now;
  Expect(move() && probes == 1, "throttle repeated motion probes");
  {
    ScopedUserDesktopInputThread input;
    Expect(!click(), "retry both host and target before the first click");
    input.LogResult("applied");
    Expect(samples == 2 && last_route == "service", "motion must not suppress click diagnostics");
  }
  Expect(!ScopedUserDesktopInputThread::IsCurrent(), "restore the caller's desktop context");
  Expect(!key() && probes == 2, "reuse a verified target for keys");
  Expect(HasHigherIntegrityForegroundWindow(), "report a verified higher-integrity window");
  Expect(!ShouldTryUserDesktopInput(false, false),
         "a higher-integrity target must allow service startup");

  now += 5001;
  target_available = false;
  {
    ScopedUserDesktopInputThread input;
    Expect(move(), "expired target should be queried again");
    input.LogResult("applied");
    Expect(samples == 3 && last_reason == "target_integrity_unknown",
           "distinguish an inaccessible target from a missing window");
  }
  target_available = true;
  Expect(!key(), "a key must not inherit a failed motion probe");

  foreground = ordinary;
  Expect(click(), "same-level click should use local input");
  switching = true;
  Expect(!key(), "refresh the foreground window if it changes during sampling");

  now += 5001;
  target_available = false;
  open_error = ERROR_ACCESS_DENIED;
  {
    ScopedUserDesktopInputThread input;
    Expect(!move(), "a denied foreground query needs the service path");
    input.LogResult("applied");
    Expect(last_reason == "foreground_access_denied" && last_route == "service",
           "distinguish a denied foreground query from a missing process");
  }
  const int denied_probes = probes;
  Expect(!move() && probes == denied_probes, "retain the denial during motion throttling");
  Expect(!click() && !key(), "persistent denial must route clicks and keys to the service");
  Expect(!ShouldTryUserDesktopInput(false, false),
         "a denied foreground query must allow the service startup path");
  Expect(!HasHigherIntegrityForegroundWindow(),
         "a denied query alone does not establish a higher integrity level");
  change_on_open = true;
  Expect(key(), "discard a denial if the foreground changed during the probe");
  change_on_open = false;
  target_available = true;
  Expect(key(), "an ordinary foreground must immediately resume local input");
  hit = higher;
  target_available = false;
  Expect(click(), "a denied background hit alone must not change the route");
  hit = nullptr;
  foreground = higher;
  open_error = ERROR_INVALID_PARAMETER;
  Expect(key(), "a stale process id must not be treated as access denied");
  open_error = ERROR_ACCESS_DENIED;
  int sends = 0;
  const auto send = [&] { ++sends; return DesktopInputResult{}; };
  Expect(!DispatchDesktopInput(key, send, send) && sends == 1,
         "never repeat input after an ambiguous service response");
}
