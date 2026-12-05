#include "stream_fullscreen.h"

namespace crossdesk {

bool WindowsStreamFullscreen::Update(HWND window, bool fullscreen) {
  if (window != clipped_window_) clipped_window_ = nullptr;
  if (!window) return false;
  if (!fullscreen) {
    if (clipped_window_) {
      SetWindowRgn(window, nullptr, TRUE);
      clipped_window_ = nullptr;
    }
    return false;
  }
  if (IsIconic(window)) return clipped_window_ != nullptr;

  MONITORINFO monitor{sizeof(monitor)};
  RECT current{};
  if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor) ||
      !GetWindowRect(window, &current)) return clipped_window_ != nullptr;

  // An OpenGL drawable exactly the size of the monitor can bypass DWM.
  // Switching back to composition for a local popup stalls presentation.
  // Keep one extra physical row above the monitor and clip it from both
  // painting and hit testing, including on vertically stacked monitors.
  RECT target = monitor.rcMonitor;
  --target.top;
  if (clipped_window_ && EqualRect(&current, &target) &&
      EqualRect(&clipped_bounds_, &target)) return true;
  const int width = target.right - target.left;
  const int height = target.bottom - target.top;
  HRGN region = CreateRectRgn(0, 1, width, height);
  if (!region) return clipped_window_ != nullptr;
  constexpr UINT flags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER;
  if (SetWindowPos(window, nullptr, target.left, target.top, width, height, flags)) {
    if (SetWindowRgn(window, region, TRUE)) {
      clipped_window_ = window;
      clipped_bounds_ = target;
      return true;  // The window now owns the region.
    }
    SetWindowPos(window, nullptr, current.left, current.top,
                 current.right - current.left, current.bottom - current.top, flags);
  }
  DeleteObject(region);
  return clipped_window_ != nullptr;
}

}  // namespace crossdesk
