/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-24
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "maximized_window_recovery.h"

#include <ShlObj.h>
#include <dwmapi.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <system_error>
#include <thread>

#include "../screen_capturer/display_label.h"
#include "../windows_thread_dpi.h"
#include "rd_log.h"

namespace crossdesk {
namespace {
struct CaptureContext {
  MaximizedWindowRecovery& recovery;
  const std::string& display;
  unsigned visible = 0, ordinary = 0, excluded = 0;
};

bool Covers(const RECT& outer, const RECT& inner) {
  return outer.left <= inner.left && outer.top <= inner.top &&
         outer.right >= inner.right && outer.bottom >= inner.bottom;
}

RECT MonitorInWorkspace(const MONITORINFO& monitor) {
  RECT frame = monitor.rcMonitor;
  OffsetRect(&frame, monitor.rcMonitor.left - monitor.rcWork.left,
             monitor.rcMonitor.top - monitor.rcWork.top);
  return frame;
}

bool IsExpandedFrame(const RECT& normal, const RECT& frame, UINT dpi) {
  const LONG dx = frame.left - normal.left, dy = frame.top - normal.top;
  const LONG limit = MulDiv(24, dpi, 96);
  return dx > 0 && dy > 0 && dx <= limit && dy <= limit &&
         normal.right - frame.right == dx && normal.bottom - frame.bottom == dy;
}

bool ExclusivePresentation() {
  QUERY_USER_NOTIFICATION_STATE state{};
  return FAILED(SHQueryUserNotificationState(&state)) ||
         state == QUNS_RUNNING_D3D_FULL_SCREEN || state == QUNS_PRESENTATION_MODE;
}
}  // namespace

bool OffscreenWindowRecovery::Poll() {
  ScopedWindowsPhysicalCoordinates coordinates;
  const int width = GetSystemMetrics(SM_CXSCREEN), height = GetSystemMetrics(SM_CYSCREEN);
  const auto now = GetTickCount64();
  if (!deadline_ || width != width_ || height != height_) {
    width_ = width;
    height_ = height;
    attempts_.clear();
    next_ = now;
    deadline_ = now + 3000;
  }
  if (now >= deadline_ || next_ > deadline_) return false;
  if (now < next_) return true;
  next_ = now + 300;
  if (coordinates.active() && width > 0 && height > 0)
    EnumWindows(Check, reinterpret_cast<LPARAM>(this));
  return next_ <= deadline_;
}

BOOL CALLBACK OffscreenWindowRecovery::Check(HWND hwnd, LPARAM context) {
  if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
  WINDOWINFO info{sizeof(info)};
  if (!GetWindowInfo(hwnd, &info) || IsRectEmpty(&info.rcWindow) ||
      (info.dwStyle & WS_CHILD) ||
      !(info.dwStyle & (WS_CAPTION | WS_THICKFRAME)) ||
      (info.dwExStyle & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE))) return TRUE;

  // Use the client rectangle so a few invisible resize-border pixels on
  // the edge of the desktop don't make a lost window appear reachable.
  const RECT& visible = IsRectEmpty(&info.rcClient) ? info.rcWindow : info.rcClient;
  if (MonitorFromRect(&visible, MONITOR_DEFAULTTONULL)) return TRUE;
  DWORD cloaked = 0;
  if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) ||
      cloaked || hwnd == GetShellWindow()) return TRUE;
  DWORD pid = 0;
  const DWORD thread = GetWindowThreadProcessId(hwnd, &pid);
  GUITHREADINFO gui{sizeof(gui)};
  if (!thread || !GetGUIThreadInfo(thread, &gui) || gui.hwndMoveSize == hwnd) return TRUE;
  MONITORINFO monitor{sizeof(monitor)};
  if (!GetMonitorInfoW(MonitorFromRect(&visible, MONITOR_DEFAULTTONEAREST), &monitor) ||
      IsRectEmpty(&monitor.rcWork)) return TRUE;

  auto& attempts = reinterpret_cast<OffscreenWindowRecovery*>(context)->attempts_[hwnd];
  if (attempts >= 3) return TRUE;
  const auto& work = monitor.rcWork;
  const auto& old = info.rcWindow;
  RECT dest = work;
  const bool zoomed = IsZoomed(hwnd) != FALSE;
  if (!zoomed) {
    const LONG width = (std::min)(old.right - old.left, work.right - work.left);
    const LONG height = (std::min)(old.bottom - old.top, work.bottom - work.top);
    dest.left += (work.right - work.left - width) / 2;
    dest.top += (work.bottom - work.top - height) / 2;
    dest.right = dest.left + width;
    dest.bottom = dest.top + height;
  } else if ((info.dwStyle & WS_CAPTION) == WS_CAPTION) {
    InflateRect(&dest, info.cxWindowBorders, info.cyWindowBorders);
  }
  // Recheck identity and geometry in case the shell moved or replaced it.
  RECT latest{};
  DWORD current_pid = 0;
  if (GetWindowThreadProcessId(hwnd, &current_pid) != thread || current_pid != pid ||
      !GetWindowRect(hwnd, &latest) || !EqualRect(&old, &latest) ||
      IsIconic(hwnd) || !IsWindowVisible(hwnd) || (IsZoomed(hwnd) != FALSE) != zoomed)
    return TRUE;
  ++attempts;
  const BOOL ok = SetWindowPos(hwnd, nullptr, dest.left, dest.top, dest.right - dest.left,
      dest.bottom - dest.top, SWP_ASYNCWINDOWPOS | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER);
  const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
  LOG_INFO("Window recovery: offscreen pid={} hwnd={} zoomed={} from=({},{},{},{}) "
           "to=({},{},{},{}) attempt={} error={}", pid, reinterpret_cast<uintptr_t>(hwnd),
           zoomed, old.left, old.top, old.right, old.bottom,
           dest.left, dest.top, dest.right, dest.bottom, attempts, error);
  return TRUE;
}

// A drag permanently invalidates the snapshot. Minimization is reversible:
// check the live show state instead of remembering a past minimize event.
// The privacy guard blocks on process handles, so it has no GUI message pump.
struct MaximizedWindowRecovery::UserActivity {
  inline static thread_local UserActivity* current = nullptr;
  std::map<HWND, std::atomic<bool>> moved;
  HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  std::atomic<bool> watching{false};
  std::thread worker;

  explicit UserActivity(const std::vector<Candidate>& windows) {
    if (!stop || !ready) return;
    for (const auto& item : windows) moved[item.original.hwnd] = false;
    try {
      worker = std::thread([this] {
        current = this;
        const auto move = SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZESTART,
                                          nullptr, OnEvent, 0, 0, WINEVENT_OUTOFCONTEXT);
        watching = move != nullptr;
        SetEvent(ready);
        while (watching && MsgWaitForMultipleObjects(1, &stop, FALSE, INFINITE, QS_ALLINPUT) ==
                               WAIT_OBJECT_0 + 1) {
          MSG message{};
          while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
        }
        watching = false;
        if (move) UnhookWinEvent(move);
        current = nullptr;
      });
      WaitForSingleObject(ready, 500);
    } catch (const std::system_error& e) {
      LOG_WARN("Window recovery: cannot start activity observer, error={}", e.code().value());
    }
  }

  ~UserActivity() {
    if (stop) SetEvent(stop);
    if (worker.joinable()) worker.join();
    if (stop) CloseHandle(stop);
    if (ready) CloseHandle(ready);
  }

  static void CALLBACK OnEvent(HWINEVENTHOOK, DWORD, HWND hwnd, LONG, LONG, DWORD, DWORD) {
    if (!current) return;
    const auto it = current->moved.find(hwnd);
    if (it != current->moved.end()) it->second = true;
  }

  const char* Veto(HWND hwnd) const {
    if (!watching) return "observer-unavailable";
    return moved.at(hwnd).load() ? "user-move-size" : nullptr;
  }
};

const char* MaximizedWindowRecovery::Window::Read(HWND window, const Window* original) {
  hwnd = window;
  thread = GetWindowThreadProcessId(hwnd, &process);
  if (!thread || !IsWindowVisible(window)) return "closed-or-hidden";
  if (!original && IsIconic(window)) return "minimized";
  WINDOWINFO info{sizeof(info)};
  if (!GetWindowInfo(hwnd, &info)) {
    retryable = true;
    return "window-info";
  }
  zoomed = IsZoomed(hwnd) != FALSE;
  bounds = info.rcWindow;
  client = info.rcClient;
  border_x = info.cxWindowBorders;
  border_y = info.cyWindowBorders;
  style = info.dwStyle & (WS_OVERLAPPEDWINDOW | WS_POPUP | WS_CHILD);
  constexpr LONG frame = WS_THICKFRAME | WS_MAXIMIZEBOX;
  if ((style & frame) != frame || (style & (WS_POPUP | WS_CHILD)) ||
      (info.dwExStyle & (WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE)))
    return "window-style";
  GUITHREADINFO gui{sizeof(gui)};
  if (!GetGUIThreadInfo(thread, &gui)) {
    retryable = true;
    return "thread-info";
  }
  if (gui.hwndMoveSize == hwnd) return "dragging";
  dpi = PrivacyWindowDpi(hwnd);
  monitor.cbSize = sizeof(monitor);
  placement.length = sizeof(placement);
  if (!dpi || !GetWindowPlacement(hwnd, &placement) ||
      !GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL), &monitor)) {
    retryable = true;
    return "layout-unavailable";
  }
  // Only admit a captionless window on a verified maximized work area.
  // During recovery its DPI, frame and work area can settle independently.
  if ((style & WS_CAPTION) != WS_CAPTION) {
    if (style & WS_CAPTION) return "window-style";
    const bool tracked_custom = original && original->CustomMaximized();
    if (!tracked_custom && (!zoomed || !EqualRect(&bounds, &monitor.rcWork) ||
                            !EqualRect(&client, &monitor.rcWork))) return "window-style";
  }
  return nullptr;
}

void MaximizedWindowRecovery::Window::Log(const char* stage, const char* reason) const {
  const auto& work = monitor.rcWork;
  const auto& screen = monitor.rcMonitor;
  LOG_INFO("Window recovery: {} {}, pid={} hwnd={} zoomed={} style={:#x} dpi={} display={} "
           "bounds=({},{},{},{}) client=({},{},{},{}) frame={}x{} "
           "screen=({},{},{},{}) work=({},{},{},{}) show={} flags={:#x} normal=({},{},{},{})",
           stage, reason, process, reinterpret_cast<uintptr_t>(hwnd), zoomed, static_cast<DWORD>(style), dpi,
           GetDisplayLabel(monitor.szDevice), bounds.left, bounds.top, bounds.right, bounds.bottom,
           client.left, client.top, client.right, client.bottom, border_x, border_y,
           screen.left, screen.top, screen.right, screen.bottom, work.left, work.top, work.right, work.bottom,
           placement.showCmd, placement.flags, placement.rcNormalPosition.left, placement.rcNormalPosition.top,
           placement.rcNormalPosition.right, placement.rcNormalPosition.bottom);
}

bool MaximizedWindowRecovery::Window::SameWindow(const Window& current) const {
  if (current.thread != thread || current.process != process) return false;
  return current.style == style ||
         (zoomed != current.zoomed && (style ^ current.style) == WS_CAPTION);
}

// Compare what will actually be repaired. An iconic window's on-screen
// rectangle says nothing about its placement the next time it is opened.
bool MaximizedWindowRecovery::Window::SameState(const Window& current) const {
  if (!SameWindow(current) || zoomed != current.zoomed || dpi != current.dpi ||
      placement.showCmd != current.placement.showCmd ||
      lstrcmpiW(monitor.szDevice, current.monitor.szDevice) ||
      !EqualRect(&monitor.rcMonitor, &current.monitor.rcMonitor) ||
      !EqualRect(&monitor.rcWork, &current.monitor.rcWork)) return false;
  if (!EqualRect(&placement.rcNormalPosition, &current.placement.rcNormalPosition)) return false;
  if (Minimized()) return placement.flags == current.placement.flags;
  return EqualRect(&bounds, &current.bounds) && EqualRect(&client, &current.client);
}

bool MaximizedWindowRecovery::Window::Fullscreen() const {
  return EqualRect(&bounds, &monitor.rcMonitor) || EqualRect(&client, &monitor.rcMonitor);
}

bool MaximizedWindowRecovery::Window::CoversWorkArea() const {
  const auto& work = monitor.rcWork;
  const LONG limit = MulDiv(24, dpi, 96);
  return zoomed && Covers(bounds, work) && !Covers(bounds, monitor.rcMonitor) &&
         work.left - bounds.left <= limit && work.top - bounds.top <= limit &&
         bounds.right - work.right <= limit && bounds.bottom - work.bottom <= limit;
}

bool MaximizedWindowRecovery::Window::HasMonitorFrame() const {
  // Some custom frames lose WS_MAXIMIZE but keep the system's maximized
  // borders. Require the measured borders on all four edges, not just a
  // large normal window or a game with a monitor-sized client rectangle.
  const auto& screen = monitor.rcMonitor;
  const UINT limit = MulDiv(24, dpi, 96);
  if (!border_x || !border_y || border_x > limit || border_y > limit ||
      Fullscreen() || EqualRect(&screen, &monitor.rcWork) || Covers(monitor.rcWork, client))
    return false;
  RECT expected = screen;
  InflateRect(&expected, static_cast<int>(border_x), static_cast<int>(border_y));
  return EqualRect(&bounds, &expected);
}

bool MaximizedWindowRecovery::Window::HasMinimizedMonitorFrame() const {
  // The iconic rectangle is unrelated to the desktop. Compare its normal
  // placement in workspace coordinates, using the monitor it belongs to.
  const auto& screen = monitor.rcMonitor;
  const auto& work = monitor.rcWork;
  if (!Minimized() || EqualRect(&screen, &work)) return false;
  return IsExpandedFrame(placement.rcNormalPosition, MonitorInWorkspace(monitor), dpi);
}

bool MaximizedWindowRecovery::Window::NeedsRepair(const Window& current) const {
  // A broken maximization uses the *monitor* plus the original frame margins.
  // Exact monitor bounds are common in fullscreen games and must be left alone.
  const auto& screen = current.monitor.rcMonitor;
  const auto& work = monitor.rcWork;
  if (current.Minimized()) {
    if (!CoversWorkArea() || EqualRect(&screen, &work)) return false;
    const auto& normal = current.placement.rcNormalPosition;
    if (EqualRect(&normal, &placement.rcNormalPosition)) return false;
    return (current.placement.flags & WPF_RESTORETOMAXIMIZED) || current.HasMinimizedMonitorFrame();
  }
  if (EqualRect(&screen, &work) || current.Fullscreen()) return false;
  // Custom maximized frames can retain the virtual size or include the
  // system resize margins in their client area after maximizing again.
  if (CustomMaximized() && current.zoomed) {
    if (current.bounds.left == work.left && current.bounds.top == work.top &&
        !EqualRect(&current.bounds, &work)) return true;
    if (current.CoversWorkArea() && !Covers(work, current.client)) return true;
  }
  if (Covers(work, current.client)) return false;
  if (current.HasMonitorFrame()) return true;
  if (!CoversWorkArea()) return false;
  const RECT overflow{screen.left + bounds.left - work.left,
                      screen.top + bounds.top - work.top,
                      screen.right + bounds.right - work.right,
                      screen.bottom + bounds.bottom - work.bottom};
  return EqualRect(&current.bounds, &overflow);
}

// A DPI change can shrink the Restore Down rectangle even when Windows
// correctly maximizes the visible frame on return to the original screen.
bool MaximizedWindowRecovery::Window::NeedsNormalPlacement(const Window& current) const {
  return CoversWorkArea() && current.CoversWorkArea() &&
         current.placement.showCmd == SW_SHOWMAXIMIZED && Covers(monitor.rcWork, current.client) &&
         !IsRectEmpty(&placement.rcNormalPosition) &&
         !EqualRect(&placement.rcNormalPosition, &current.placement.rcNormalPosition);
}

bool MaximizedWindowRecovery::Window::Repair(const Window& current, bool fallback) const {
  BOOL result;
  if (current.Minimized()) {
    // Keep it minimized. Restore the original normal rectangle and let
    // Windows maximize it only when the user opens it again.
    auto saved = placement;
    saved.flags = WPF_ASYNCWINDOWPLACEMENT | WPF_RESTORETOMAXIMIZED;
    saved.showCmd = SW_SHOWMINIMIZED;
    result = SetWindowPlacement(hwnd, &saved);
  } else if (!fallback && !current.zoomed && GetForegroundWindow() == hwnd) {
    // Preserve the user's normal (unmaximized) placement. Maximizing can
    // activate a window, so only do this for the existing foreground window.
    auto saved = placement;
    // A snapshot taken after the flag was already lost can itself contain
    // the oversized normal rect. Keep Restore Down inside the workspace.
    if (!zoomed) {
      saved.rcNormalPosition = monitor.rcWork;
      OffsetRect(&saved.rcNormalPosition, monitor.rcMonitor.left - monitor.rcWork.left,
                 monitor.rcMonitor.top - monitor.rcWork.top);
    }
    saved.flags = WPF_ASYNCWINDOWPLACEMENT;
    saved.showCmd = SW_SHOWMAXIMIZED;
    result = SetWindowPlacement(hwnd, &saved);
  } else {
    const auto& rect = !fallback && current.zoomed && CoversWorkArea() ? bounds : monitor.rcWork;
    result = SetWindowPos(hwnd, nullptr, rect.left, rect.top, rect.right - rect.left,
                          rect.bottom - rect.top, SWP_ASYNCWINDOWPOS | SWP_NOACTIVATE |
                          SWP_NOZORDER | SWP_NOOWNERZORDER);
  }
  if (!result) LOG_WARN("Window recovery: request failed, pid={}, error={}", process, GetLastError());
  return result != FALSE;
}

BOOL CALLBACK MaximizedWindowRecovery::Save(HWND hwnd, LPARAM context) {
  auto& capture = *reinterpret_cast<CaptureContext*>(context);
  if (!IsWindowVisible(hwnd)) return TRUE;
  ++capture.visible;
  Window window;
  if (const auto* reason = window.Read(hwnd)) {
    ++capture.excluded;
    if (IsZoomed(hwnd) || window.retryable) window.Log("capture-skip", reason);
    return TRUE;
  }
  if (!capture.display.empty() && GetDisplayLabel(window.monitor.szDevice) != capture.display) {
    ++capture.excluded;
    return TRUE;
  }
  const bool normal_max = window.CoversWorkArea();
  if (window.Fullscreen() || (!normal_max && !window.HasMonitorFrame())) {
    ++capture.ordinary;
    if (window.zoomed || Covers(window.bounds, window.monitor.rcMonitor))
      window.Log("capture-skip", window.Fullscreen() ? "fullscreen" : "geometry");
    return TRUE;
  }
  window.Log("capture", normal_max ? "maximized" : "monitor-frame");
  capture.recovery.windows_.push_back({window});
  return TRUE;
}

MaximizedWindowRecovery::MaximizedWindowRecovery(const std::string& display) {
  ScopedWindowsPhysicalCoordinates coordinates;
  if (!coordinates.active() || ExclusivePresentation()) {
    LOG_INFO("Window recovery: capture skipped, DPI unavailable or exclusive presentation");
    return;
  }
  CaptureContext context{*this, display};
  EnumWindows(Save, reinterpret_cast<LPARAM>(&context));
  LOG_INFO("Window recovery: snapshot display={} visible={} excluded={} ordinary={} candidates={}",
           display.empty() ? "all" : display, context.visible, context.excluded,
           context.ordinary, windows_.size());
  if (windows_.empty()) return;
  GetWindowRect(FindWindowW(L"Shell_TrayWnd", nullptr), &taskbar_);
  activity_ = std::make_shared<UserActivity>(windows_);
}

void MaximizedWindowRecovery::BeforeRestore(bool leaving_virtual_display) {
  ScopedWindowsPhysicalCoordinates coordinates;
  const auto stage = leaving_virtual_display ? "before-vdd-release" : "before-mode-restore";
  // The virtual work area, DPI and maximize flag can all be transient here.
  // Never require the virtual desktop to match the physical snapshot.
  const auto discard = [&](Candidate& item) {
    const auto& original = item.original;
    if (const auto* reason = activity_->Veto(original.hwnd)) {
      original.Log(stage, reason);
      return true;
    }
    Window current;
    if (!coordinates.active()) {
      original.Log(stage, "waiting-for-dpi");
      return false;
    }
    if (const auto* reason = current.Read(original.hwnd, &original)) {
      current.Log(stage, reason);
      return !current.retryable;
    }
    if (!original.SameWindow(current)) {
      current.Log(stage, "identity-or-style-changed");
      return true;
    }
    if (!leaving_virtual_display && lstrcmpiW(current.monitor.szDevice, original.monitor.szDevice)) {
      current.Log(stage, "other-monitor");
      return true;
    }
    if (current.Minimized()) {
      // On unplug Windows may keep the IDD's expanded frame as the normal
      // rectangle and clear WPF_RESTORETOMAXIMIZED. It can only be recognized
      // against the virtual monitor while that monitor is still attached.
      if (leaving_virtual_display && original.CoversWorkArea() &&
          current.HasMinimizedMonitorFrame() &&
          !EqualRect(&current.placement.rcNormalPosition, &original.placement.rcNormalPosition)) {
        item.virtual_restore_frame = MonitorInWorkspace(current.monitor);
        current.Log(stage, "minimized-virtual-frame");
        return false;
      }
      current.Log(stage, "retained-minimized");
      return false;
    }
    if (!EqualRect(&current.monitor.rcWork, &current.monitor.rcMonitor)) {
      if (current.Fullscreen()) {
        if (leaving_virtual_display && original.CustomMaximized() && current.zoomed) return false;
        current.Log(stage, "fullscreen");
        return true;
      }
      if (!current.zoomed && Covers(current.monitor.rcWork, current.bounds) &&
          !EqualRect(&current.bounds, &current.monitor.rcWork)) {
        current.Log(stage, "restored-or-snapped");
        return true;
      }
    }
    current.Log(stage, "retained");
    return false;
  };
  for (auto it = windows_.begin(); it != windows_.end();) {
    if (discard(*it)) it = windows_.erase(it);
    else ++it;
  }
  if (windows_.empty()) activity_.reset();
}

bool MaximizedWindowRecovery::Poll(bool desktop_ready) {
  const auto now = GetTickCount64();
  if (windows_.empty()) return false;
  if (deadline_ && now >= deadline_) {
    for (const auto& item : windows_)
      LOG_INFO("Window recovery: timeout pid={} reason={} requests={}",
               item.original.process, item.waiting, item.requests);
    windows_.clear();
    if (waiting_for_open_.empty()) activity_.reset();
    return false;
  }
  if (now < next_poll_) return true;
  if (!deadline_) deadline_ = now + 3000;
  next_poll_ = now + 100;

  ScopedWindowsPhysicalCoordinates coordinates;
  RECT tray{};
  const bool tray_ready = IsRectEmpty(&taskbar_) ||
      (GetWindowRect(FindWindowW(L"Shell_TrayWnd", nullptr), &tray) && EqualRect(&tray, &taskbar_));
  const auto finished = [&](Candidate& item) {
    const auto& original = item.original;
    if (const auto* reason = activity_->Veto(original.hwnd)) {
      original.Log("skip", reason);
      return true;
    }
    const auto wait = [&](const char* reason) {
      item.waiting = reason;
      item.stable_since = 0;
      return false;
    };
    if (!desktop_ready || !coordinates.active()) return wait("desktop");
    if (!tray_ready) return wait("taskbar");
    Window current;
    if (const auto* reason = current.Read(original.hwnd, &original)) {
      if (current.retryable) return wait(reason);
      current.Log("skip", reason);
      return true;
    }
    if (!original.SameWindow(current)) {
      current.Log("skip", "identity-or-style-changed");
      return true;
    }
    const bool minimized = current.Minimized();
    if (!minimized && current.dpi != original.dpi) return wait("dpi");
    if (lstrcmpiW(current.monitor.szDevice, original.monitor.szDevice)) return wait("monitor");
    if (!EqualRect(&current.monitor.rcMonitor, &original.monitor.rcMonitor) ||
        !EqualRect(&current.monitor.rcWork, &original.monitor.rcWork)) return wait("work-area");
    if (!minimized && current.Fullscreen()) {
      if (current.zoomed && original.CustomMaximized()) return wait("fullscreen");
      current.Log("skip", "fullscreen");
      return true;
    }

    if (!item.stable_since || !item.last.SameState(current)) {
      // A pending restore-on-open request is not a failed visible resize.
      if (item.last.Minimized() != minimized) {
        item.requests = 0;
        item.normal_requested = false;
      }
      item.last = current;
      item.stable_since = now;
      item.waiting = "window-settling";
      return false;
    }
    const auto stable = now - item.stable_since;
    if (stable < 200) return false;
    // The frame thickness may change with DPI (e.g. 9 to 8 px). Require
    // symmetric margins around the same IDD, not identical border pixels.
    const bool retained_frame = !current.zoomed && !IsRectEmpty(&item.virtual_restore_frame) &&
        !EqualRect(&current.placement.rcNormalPosition, &original.placement.rcNormalPosition) &&
        IsExpandedFrame(current.placement.rcNormalPosition, item.virtual_restore_frame, current.dpi);
    const bool repair = retained_frame || original.NeedsRepair(current);
    const bool normal_only = !repair && original.NeedsNormalPlacement(current);
    const bool requested = item.requests || item.normal_requested;
    if (!repair && !requested && stable < 800) return false;
    if (!repair && !normal_only) {
      if (minimized) {
        // A custom title bar may drop its caption only after Windows
        // computed the maximized bounds, leaving the resize margins visible.
        if (item.requests && original.CustomMaximized() &&
            !IsRectEmpty(&item.virtual_restore_frame) &&
            EqualRect(&current.placement.rcNormalPosition, &original.placement.rcNormalPosition)) {
          waiting_for_open_.push_back(original);
          reopen_deadline_ = now + 30000;
        }
        current.Log(item.requests ? "verified" : "skip", "kept-minimized");
        return true;
      }
      const bool fits = Covers(current.monitor.rcWork, current.client);
      current.Log(requested && fits ? "verified" : "skip",
                  fits ? "inside-work-area" : "not-maximized-frame");
      return true;
    }
    if (ExclusivePresentation()) {
      current.Log("skip", "exclusive-presentation");
      return true;
    }
    // Both placement APIs are asynchronous. Verify the actual client area
    // and allow one non-activating resize if the original request was ignored.
    if (requested && now - item.requested_at < 500) return false;
    if (normal_only ? item.normal_requested : item.requests >= 2) {
      current.Log("unresolved", normal_only ? "restore-down" : "still-overlapping");
      return true;
    }
    const bool fallback = item.requests != 0;
    // The foreground/shell check above may have dispatched messages since
    // the snapshot. Never apply an old placement to a different window or
    // re-minimize a window that the user just opened.
    Window latest;
    if (latest.Read(original.hwnd, &original) || !current.SameState(latest) ||
        minimized != (IsIconic(original.hwnd) != FALSE)) return wait("window-changed");
    if (const auto* reason = activity_->Veto(original.hwnd)) {
      current.Log("skip", reason);
      return true;
    }
    if (normal_only) {
      // Preserve the current maximized state and the shell's current
      // min/max positions. Both normal rectangles use workspace coordinates.
      auto saved = latest.placement;
      saved.flags = WPF_ASYNCWINDOWPLACEMENT;
      saved.rcNormalPosition = original.placement.rcNormalPosition;
      current.Log("request", "restore-down");
      if (!SetWindowPlacement(original.hwnd, &saved)) {
        LOG_WARN("Window recovery: placement failed, pid={}, error={}", original.process, GetLastError());
        return true;
      }
      item.normal_requested = true;
    } else {
      current.Log("request", minimized ? "restore-on-open" : fallback ? "retry-fit" : "taskbar-overlap");
      if (!original.Repair(current, fallback)) return true;
      ++item.requests;
    }
    item.requested_at = now;
    return wait("verification");
  };
  for (auto it = windows_.begin(); it != windows_.end();) {
    if (finished(*it)) it = windows_.erase(it);
    else ++it;
  }
  if (windows_.empty() && waiting_for_open_.empty()) activity_.reset();
  return !windows_.empty();
}

bool MaximizedWindowRecovery::PollReopened() {
  if (waiting_for_open_.empty() || GetTickCount64() >= reopen_deadline_) return false;
  for (auto it = waiting_for_open_.begin(); it != waiting_for_open_.end();) {
    if (IsIconic(it->hwnd)) {
      ++it;
      continue;
    }
    // Reuse the ordinary identity, drag, DPI and taskbar checks. Never
    // restore a minimized window just to measure its client rectangle.
    if (IsWindowVisible(it->hwnd) && !activity_->Veto(it->hwnd)) {
      windows_.push_back({*it});
      deadline_ = next_poll_ = 0;
    }
    it = waiting_for_open_.erase(it);
  }
  return !waiting_for_open_.empty() || !windows_.empty();
}

}  // namespace crossdesk
