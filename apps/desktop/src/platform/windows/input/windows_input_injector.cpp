#include "windows_input_injector.h"

#include <array>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <thread>
#include <utility>

#include "desktop_transition_policy.h"
#include "display_info.h"
#include "interactive_desktop.h"
#include "rd_log.h"
#include "screen_capturer/display_label.h"
#include "unattended_security.h"
#include "windows_input_marker.h"
#include "windows_thread_dpi.h"

namespace crossdesk {
namespace {

struct InputDisplayLookup {
  const std::string& name;
  std::optional<RECT> bounds;

  bool Read(HMONITOR monitor) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info) || IsRectEmpty(&info.rcMonitor) ||
        GetDisplayLabel(info.szDevice) != name)
      return false;
    bounds = info.rcMonitor;
    return true;
  }

  static BOOL CALLBACK Visit(HMONITOR monitor, HDC, LPRECT, LPARAM context) {
    auto& lookup = *reinterpret_cast<InputDisplayLookup*>(context);
    return lookup.Read(monitor) ? FALSE : TRUE;
  }
};

bool IsVMwareWindow(HWND window) {
  wchar_t name[64]{};
  if (!window || !GetClassNameW(window, name, 64)) return false;
  return wcscmp(name, L"VMUIFrame") == 0 || wcscmp(name, L"MKSEmbedded") == 0 ||
         wcscmp(name, L"VMware.GuestWindow") == 0;
}

std::optional<DWORD> ProcessIntegrity(HANDLE process) {
  HANDLE token = nullptr;
  if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return {};
  constexpr size_t size = sizeof(TOKEN_MANDATORY_LABEL) + SECURITY_MAX_SID_SIZE;
  alignas(TOKEN_MANDATORY_LABEL) BYTE buffer[size];
  DWORD bytes = 0;
  const BOOL ok = GetTokenInformation(token, TokenIntegrityLevel, buffer,
                                      sizeof(buffer), &bytes);
  CloseHandle(token);
  if (!ok) return {};
  const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer);
  const auto sid = label->Label.Sid;
  if (!sid || !IsValidSid(sid)) return {};
  const auto count = *GetSidSubAuthorityCount(sid);
  if (!count) return {};
  return *GetSidSubAuthority(sid, count - 1);
}

std::optional<DWORD> HostIntegrity() {
  // Retry a transient token failure on the next event or status sample.
  static thread_local std::optional<DWORD> level;
  if (!level) level = ProcessIntegrity(GetCurrentProcess());
  return level;
}

struct IntegrityProbe {
  std::optional<DWORD> level;
  bool access_denied = false;
};

// Keep a bounded set of process handles on the input thread. The handle
// identifies the original process even if its PID is subsequently reused.
IntegrityProbe TargetIntegrity(DWORD pid, bool motion) {
  struct Entry {
    DWORD pid = 0;
    std::unique_ptr<void, decltype(&CloseHandle)> process{nullptr, CloseHandle};
    IntegrityProbe probe;
    ULONGLONG expires = 0;
  };
  static thread_local std::array<Entry, 4> cache;
  static thread_local size_t next = 0;
  const auto now = GetTickCount64();
  Entry* slot = nullptr;
  for (auto& cached : cache) {
    if (cached.pid != pid) continue;
    slot = &cached;
    // A move can race a newly activated process. Throttle failed probes for
    // motion only: the next click, wheel or key needs its own decision.
    if (now >= cached.expires || (!motion && !cached.probe.level)) break;
    if (!cached.process) return cached.probe;
    DWORD status = 0;
    if (GetExitCodeProcess(cached.process.get(), &status) && status == STILL_ACTIVE)
      return cached.probe;
    break;
  }
  auto& entry = slot ? *slot : cache[next++ % cache.size()];
  entry.pid = pid;
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  // Replacing a cached handle can change the thread's last error.
  const bool denied = !process && GetLastError() == ERROR_ACCESS_DENIED;
  entry.process.reset(process);
  entry.probe = {process ? ProcessIntegrity(process) : std::nullopt, denied};
  // Recheck an inaccessible token promptly and refresh long-lived processes.
  entry.expires = now + (entry.probe.level ? 5000 : 100);
  return entry.probe;
}

struct InputResult {
  UINT sent;
  DWORD error;
  bool requires_worker = false;
};

// Only complete printable ASCII commits from BuildWindowsTextInputs qualify.
// In particular a forwarded VK_PACKET edge, Tab and Enter remain real keys.
bool IsAsciiCommit(const INPUT* inputs, UINT count) {
  // Each character needs a posted message. Leave room in the foreground
  // thread's queue (normally 10,000 messages) for the application itself.
  constexpr UINT kMaxPostedCharacters = 4096;
  if (count < 2 || count % 2 || count / 2 > kMaxPostedCharacters) return false;
  for (UINT i = 0; i < count; ++i) {
    const auto& input = inputs[i];
    if (input.type != INPUT_KEYBOARD || input.ki.wVk != 0 ||
        input.ki.dwExtraInfo != kInjectedKeyboardInputMarker ||
        input.ki.dwFlags != (KEYEVENTF_UNICODE | (i % 2 ? KEYEVENTF_KEYUP : 0)) ||
        input.ki.wScan < 0x20 || input.ki.wScan > 0x7e ||
        (i % 2 && input.ki.wScan != inputs[i - 1].ki.wScan)) return false;
  }
  return true;
}

HWND ForegroundTextFocus() {
  GUITHREADINFO gui{sizeof(gui)};
  if (!GetGUIThreadInfo(0, &gui) || !gui.hwndFocus || !gui.hwndActive ||
      gui.hwndActive != GetForegroundWindow() ||
      (gui.flags & (GUI_INMENUMODE | GUI_SYSTEMMENUMODE | GUI_POPUPMENUMODE |
                    GUI_INMOVESIZE))) return nullptr;
  return gui.hwndFocus;
}

// Chinese IMEs can consume VK_PACKET as new composition input. Deliver the
// resulting WM_CHAR directly only to controls known to accept it on its own.
// TSF profiles can report a Chinese layout even when ImmIsIME returns false.
bool AcceptsDirectCharacters(HWND focus) {
  const DWORD thread = GetWindowThreadProcessId(focus, nullptr);
  if (!thread || PRIMARYLANGID(LOWORD(GetKeyboardLayout(thread))) != LANG_CHINESE ||
      !IsWindowUnicode(focus)) return false;
  for (int key : {VK_CONTROL, VK_MENU, VK_SHIFT, VK_LWIN, VK_RWIN}) {
    if (GetAsyncKeyState(key) < 0) return false;
  }
  wchar_t name[64]{};
  if (!RealGetWindowClassW(focus, name, 64)) return false;
  if (_wcsicmp(name, L"Chrome_WidgetWin_1") == 0) return true;
  if (_wcsicmp(name, L"Edit") != 0 && _wcsicmp(name, L"RichEdit20W") != 0 &&
      _wcsicmp(name, L"RichEdit50W") != 0 && _wcsicmp(name, L"RichEditD2DPT") != 0)
    return false;
  const LONG style = GetWindowLongW(focus, GWL_STYLE);
  return style && !(style & ES_PASSWORD);
}

std::optional<InputResult> PostAsciiCommit(const ScopedInteractiveDesktop& desktop,
                                           const INPUT* inputs, UINT count) {
  if (!IsAsciiCommit(inputs, count)) return {};
  const HWND focus = ForegroundTextFocus();
  if (!focus || !AcceptsDirectCharacters(focus)) return {};
  for (UINT i = 0; i < count; i += 2) {
    // Never split one commit across windows or replay a posted prefix. Each
    // WM_CHAR accounts for both edges in the caller's SendInput count.
    if (!desktop.IsReceivingInput() || ForegroundTextFocus() != focus)
      return InputResult{i, ERROR_CANCELLED};
    if (!PostMessageW(focus, WM_CHAR, inputs[i].ki.wScan, 1)) {
      const DWORD error = GetLastError();
      if (i) return InputResult{i, error ? error : ERROR_GEN_FAILURE};
      // Fall back to SendInput only if nothing was queued and the original
      // target is still active. Cancellation must not trigger a service retry.
      if (!desktop.IsReceivingInput() || ForegroundTextFocus() != focus)
        return InputResult{0, ERROR_CANCELLED};
      return {};
    }
  }
  return InputResult{count, ERROR_SUCCESS};
}

InputResult InjectOnUserDesktop(INPUT* inputs, UINT count) {
  if (!IsCurrentSessionUnlocked()) {
    return {0, ERROR_REQUIRES_INTERACTIVE_WINDOWSTATION};
  }
  ScopedInteractiveDesktop desktop;
  if (!desktop.Bind(L"")) {
    const DWORD error = GetLastError();
    // A library may have created a window/hook on an opted-in thread. This
    // failure occurs before SendInput, so retrying on the worker is safe.
    return {0, error != ERROR_SUCCESS ? error : ERROR_GEN_FAILURE,
            error == ERROR_BUSY};
  }
  if (!desktop.IsReceivingInput()) {
    return {0, ERROR_REQUIRES_INTERACTIVE_WINDOWSTATION};
  }
  // Lock screens and UAC still require the session-checked service path.
  if (_wcsicmp(desktop.name().c_str(), L"Default") != 0) {
    return {0, ERROR_ACCESS_DENIED};
  }
  if (auto posted = PostAsciiCommit(desktop, inputs, count)) return *posted;
  SetLastError(ERROR_SUCCESS);
  const UINT sent = SendInput(count, inputs, sizeof(INPUT));
  if (sent == count) return {sent, ERROR_SUCCESS};
  const DWORD error = GetLastError();
  return {sent, error != ERROR_SUCCESS ? error : ERROR_GEN_FAILURE};
}

class UserDesktopInputWorker {
 public:
  UserDesktopInputWorker() : thread_([this] { Run(); }) {}

  ~UserDesktopInputWorker() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    wake_.notify_one();
    thread_.join();
  }

  InputResult Send(INPUT* inputs, UINT count) {
    std::packaged_task<InputResult()> task(
        [inputs, count] { return InjectOnUserDesktop(inputs, count); });
    auto result = task.get_future();
    {
      std::lock_guard<std::mutex> lock(mutex_);
      pending_.push(std::move(task));
    }
    wake_.notify_one();
    return result.get();
  }

 private:
  void Run() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
      wake_.wait(lock, [this] { return stopping_ || !pending_.empty(); });
      if (pending_.empty()) return;
      auto task = std::move(pending_.front());
      pending_.pop();
      lock.unlock();
      task();
      lock.lock();
    }
  }

  std::mutex mutex_;
  std::condition_variable wake_;
  std::queue<std::packaged_task<InputResult()>> pending_;
  bool stopping_ = false;
  std::thread thread_;
};

}  // namespace

void WindowsInputRoute::LogResult(bool local, bool delivered) const {
  if (!reason && local == UseLocal()) return;
  // A stream of moves should not suppress diagnostics for the next click.
  static thread_local ULONGLONG last_move = 0, last_pointer = 0, last_key = 0;
  const bool keyboard = kind == WindowsInputKind::keyboard;
  const bool motion = kind == WindowsInputKind::mouse_move;
  auto& last = keyboard ? last_key : (motion ? last_move : last_pointer);
  const auto now = GetTickCount64();
  if (last && now - last < 2000) return;
  last = now;
  const char* name = keyboard ? "keyboard" : (motion ? "motion" : "pointer");
  LOG_INFO("Windows input: kind={}, reason={}, selected={}, final={}, "
           "service_available={}, outcome={}",
           name, reason ? reason : "input_retry", UseLocal() ? "local" : "service",
           local ? "local" : "service", service_available,
           delivered ? "applied" : "failed");
}

DesktopInputResult LocalInputResult(UINT sent, size_t requested, DWORD error) {
  // A text commit is a batch. Never replay a partially inserted batch.
  if (sent == requested) return {true};
  if (!sent && (IsDesktopTransitionInputError(error) || error == ERROR_GEN_FAILURE))
    return {false, DesktopInputRetry::service};
  return {};
}

std::optional<RECT> GetWindowsInputDisplayBounds(const DisplayInfo& display) {
  if (display.width <= 0 || display.height <= 0 || display.name.empty()) return {};
  ScopedWindowsPhysicalCoordinates coordinates;
  InputDisplayLookup lookup{display.name, std::nullopt};
  // Capture can still hold an old handle when Windows replaces it during a
  // mode switch. Find the same output instead of following the primary display.
  if (!display.handle || !lookup.Read(static_cast<HMONITOR>(display.handle)))
    EnumDisplayMonitors(nullptr, nullptr, InputDisplayLookup::Visit,
                        reinterpret_cast<LPARAM>(&lookup));
  return lookup.bounds;
}

bool HasHigherIntegrityForegroundWindow() {
  DWORD pid = 0;
  if (!GetWindowThreadProcessId(GetForegroundWindow(), &pid) || !pid) return false;
  const auto self = HostIntegrity();
  const auto target = TargetIntegrity(pid, false).level;
  return self && target && *target > *self;
}

bool ShouldLogWindowsInputFailure() {
  // An unavailable service can reject every move and every keyboard heartbeat.
  static thread_local ULONGLONG next_log = 0;
  const auto now = GetTickCount64();
  if (now < next_log) return false;
  next_log = now + 2000;
  return true;
}

WindowsInputRoute SelectWindowsInputRoute(bool consent, bool service_available,
                                          WindowsInputKind kind,
                                          const POINT* mouse_target) {
  using Path = WindowsInputRoute::Path;
  const auto route = [&](Path path, const char* reason = nullptr) {
    return WindowsInputRoute{path, kind, service_available, reason};
  };
  if (consent || !IsDefaultDesktopReceivingInput()) return route(Path::service);
  static const bool is_system = IsLocalSystemProcess();
  if (is_system) return route(Path::local);

  const auto self = HostIntegrity();
  const bool motion = kind == WindowsInputKind::mouse_move;
  const char* unknown = nullptr;
  // GetGUIThreadInfo follows the foreground queue, which can change even
  // during OpenProcess. Discard the entire sample and retry at most once.
  for (int attempt = 0; attempt < 2; ++attempt) {
    const HWND foreground = GetForegroundWindow();
    GUITHREADINFO gui{sizeof(GUITHREADINFO)};
    const bool have_gui = GetGUIThreadInfo(0, &gui) != FALSE;
    if (!have_gui) gui = {};
    const HWND hit = mouse_target ? WindowFromPhysicalPoint(*mouse_target) : nullptr;
    // VMware's outer frame and guest surface can run at different levels.
    const bool vmware = service_available &&
                        (IsVMwareWindow(foreground) || IsVMwareWindow(hit));
    unknown = !foreground || !have_gui || (mouse_target && !hit)
                  ? "window_unknown" : nullptr;
    const HWND recipient =
        kind == WindowsInputKind::keyboard ? gui.hwndFocus : gui.hwndCapture;
    DWORD foreground_pid = 0, previous = 0;
    bool denied = false, higher = false;
    // Menus and mouse capture can receive input outside their window bounds.
    for (HWND window : {foreground, gui.hwndMenuOwner, recipient, hit}) {
      if (!window || (window == foreground && foreground_pid)) continue;
      DWORD pid = 0;
      if (!GetWindowThreadProcessId(window, &pid) || !pid) {
        unknown = "window_unknown";
        continue;
      }
      if (window == foreground) foreground_pid = pid;
      if (pid == previous || pid == GetCurrentProcessId()) continue;
      previous = pid;
      const auto target = TargetIntegrity(pid, motion);
      if (!target.level) {
        if (window == foreground && target.access_denied) denied = true;
        unknown = "target_integrity_unknown";
      } else if (self && *target.level > *self) {
        higher = true;
        break;
      }
    }

    DWORD owner = 0;
    if (GetForegroundWindow() != foreground ||
        (foreground && (!GetWindowThreadProcessId(foreground, &owner) ||
                        !owner || owner != foreground_pid))) {
      unknown = "foreground_changed";
      continue;
    }
    if (vmware) return route(Path::service);
    if (higher) return route(Path::service, "higher_integrity");
    // A denied query alone doesn't establish higher integrity. Prefer the
    // service, including startup, but allow a pre-write connection failure
    // to fall back on the ordinary desktop if no recipient requires it.
    if (denied) return route(Path::prefer_service, "foreground_access_denied");
    if (!self) unknown = "host_integrity_unknown";
    if (!unknown) return route(Path::local);
    break;
  }

  // Keep the existing desktop policy for other failures and unstable focus.
  static const bool elevated = IsAdministratorProcess();
  const bool local = PreferUserDesktopInput(true, false, service_available, elevated);
  return route(local ? Path::local : Path::service, unknown);
}

UINT SendInputOnUserDesktop(const INPUT& input) {
  INPUT copy = input;
  return SendInputOnUserDesktop(&copy, 1);
}

UINT SendInputOnUserDesktop(INPUT* inputs, UINT count) {
  if (!inputs || count == 0) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return 0;
  }
  InputResult result{0, ERROR_SUCCESS, true};
  if (ScopedUserDesktopInputThread::IsCurrent())
    result = InjectOnUserDesktop(inputs, count);
  if (result.requires_worker) {
    static UserDesktopInputWorker worker;
    result = worker.Send(inputs, count);
  }
  const DWORD error = result.error;
  if (error != ERROR_SUCCESS) {
    // Include session identity even when Windows reports no useful SendInput
    // error (for example UIPI). Keep repeated mouse-move failures bounded.
    static std::mutex log_mutex;
    static ULONGLONG last_log_tick = 0;
    std::lock_guard<std::mutex> lock(log_mutex);
    const ULONGLONG now = GetTickCount64();
    if (last_log_tick == 0 || now - last_log_tick >= 2000) {
      DWORD session_id = 0xFFFFFFFF;
      ProcessIdToSessionId(GetCurrentProcessId(), &session_id);
      LOG_WARN("User desktop input unavailable: session_id={}, error={}",
               session_id, error);
      last_log_tick = now;
    }
  }
  SetLastError(error);
  return result.sent;
}

}  // namespace crossdesk
