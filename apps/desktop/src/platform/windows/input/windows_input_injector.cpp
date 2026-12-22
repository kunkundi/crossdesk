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

void ScopedUserDesktopInputThread::SampleRoute(
    const char* reason, bool local, bool service_available, WindowsInputKind kind,
    bool motion) {
  if (!current_) return;
  // A stream of moves should not suppress diagnostics for the next click.
  static thread_local ULONGLONG last_move = 0, last_pointer = 0, last_key = 0;
  const bool keyboard = kind == WindowsInputKind::keyboard;
  auto& last = keyboard ? last_key : (motion ? last_move : last_pointer);
  const auto now = GetTickCount64();
  if (last && now - last < 2000) return;
  last = now;
  const char* name = keyboard ? "keyboard" : (motion ? "motion" : "pointer");
  current_->reason_ = reason;
  current_->kind_ = name;
  current_->local_ = local;
  current_->service_available_ = service_available;
}

void ScopedUserDesktopInputThread::LogResult(const char* outcome) const {
  if (!reason_) return;
  LOG_INFO("Windows input: kind={}, reason={}, selected={}, service_available={}, outcome={}",
           kind_, reason_, local_ ? "local" : "service", service_available_, outcome);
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
  static const auto self = ProcessIntegrity(GetCurrentProcess());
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

bool ShouldTryUserDesktopInput(bool consent, bool service_available,
                               WindowsInputKind kind,
                               const POINT* mouse_target) {
  if (consent || !IsDefaultDesktopReceivingInput()) return false;
  static const bool is_system = IsLocalSystemProcess();
  if (is_system) return true;

  // A menu can capture clicks outside its bounds. Re-sample ownership on
  // every event, even if the foreground window and pointer haven't changed.
  HWND foreground = GetForegroundWindow();
  GUITHREADINFO gui{sizeof(GUITHREADINFO)};
  bool have_gui = GetGUIThreadInfo(0, &gui) != FALSE;
  // GetGUIThreadInfo(0) follows the foreground queue. An activating window
  // can change it between samples. Refresh once, before any input is sent.
  const HWND current = GetForegroundWindow();
  if (current != foreground) {
    foreground = current;
    gui = {sizeof(GUITHREADINFO)};
    have_gui = GetGUIThreadInfo(0, &gui) != FALSE;
  }
  if (!have_gui) gui = {};
  const HWND hit = mouse_target ? WindowFromPhysicalPoint(*mouse_target) : nullptr;
  // VMware's outer frame and guest surface can run at different levels.
  if (service_available && (IsVMwareWindow(foreground) || IsVMwareWindow(hit)))
    return false;

  // A transient failure on the first event must not disable comparisons
  // for the lifetime of the host.
  static thread_local std::optional<DWORD> self;
  if (!self) self = ProcessIntegrity(GetCurrentProcess());
  const bool motion = kind == WindowsInputKind::mouse && !mouse_target;
  const char* unknown = nullptr;
  if (!foreground || !have_gui || (mouse_target && !hit)) unknown = "window_unknown";
  const HWND recipient =
      kind == WindowsInputKind::mouse ? gui.hwndCapture : gui.hwndFocus;
  DWORD previous = 0;
  for (HWND window : {foreground, gui.hwndMenuOwner, recipient, hit}) {
    if (!window) continue;
    DWORD pid = 0;
    if (!GetWindowThreadProcessId(window, &pid) || !pid) {
      unknown = "window_unknown";
      continue;
    }
    if (pid == previous || pid == GetCurrentProcessId()) continue;
    previous = pid;
    const auto target = TargetIntegrity(pid, motion);
    if (!target.level) {
      // Even an elevated host can be denied a limited query on the foreground
      // process. Local SendInput may then report success without moving the
      // cursor. Recheck ownership before routing through the service path,
      // which can start a registered service that is not running yet.
      if (target.access_denied && window == foreground &&
          GetForegroundWindow() == window) {
        DWORD owner = 0;
        if (GetWindowThreadProcessId(window, &owner) && owner == pid) {
          ScopedUserDesktopInputThread::SampleRoute(
              "foreground_access_denied", false, service_available, kind, motion);
          return false;
        }
      }
      unknown = "target_integrity_unknown";
      continue;
    }
    if (!self || *target.level <= *self) continue;
    // A hotkey can activate an elevated window before its key-up. Local
    // SendInput may report success and silently lose the release. Let the
    // service path handle startup, including when the service was not running.
    ScopedUserDesktopInputThread::SampleRoute(
        "higher_integrity", false, service_available, kind, motion);
    return false;
  }
  if (!self) unknown = "host_integrity_unknown";
  if (!unknown) return true;
  // During focus transitions or for inaccessible processes retain the
  // previous desktop policy. Missing information alone isn't a new grant.
  static const bool elevated = IsAdministratorProcess();
  const bool local = PreferUserDesktopInput(true, false, service_available, elevated);
  ScopedUserDesktopInputThread::SampleRoute(unknown, local, service_available, kind, motion);
  return local;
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
