#pragma once

#include <slint.h>

#if defined(_WIN32)
#include <windows.h>

#include <algorithm>
#include <cmath>
#endif

namespace crossdesk {

#if defined(_WIN32)
inline bool CenterWindowOnMonitor(const slint::Window& window, const slint::Window& anchor,
                                  float logical_width, float logical_height) {
  const HWND hwnd = window.win32_hwnd();
  if (!hwnd) return false;
  const HWND anchor_hwnd = anchor.win32_hwnd();
  const auto target = MonitorFromWindow(anchor_hwnd ? anchor_hwnd : hwnd, MONITOR_DEFAULTTONEAREST);
  MONITORINFO monitor{sizeof(monitor)};
  RECT frame{}, client{};
  if (!GetMonitorInfoW(target, &monitor) || !GetWindowRect(hwnd, &frame) ||
      !GetClientRect(hwnd, &client)) return false;

  // The first placement moves the hidden HWND to the target monitor. Recompute
  // from the saved client size after its DPI and custom frame have settled.
  const auto& work = monitor.rcWork;
  const LONG available_width = work.right - work.left;
  const LONG available_height = work.bottom - work.top;
  const float scale = window.scale_factor();
  if (available_width <= 0 || available_height <= 0 || !(scale > 0)) return false;
  const LONG border_width = (frame.right - frame.left) - client.right;
  const LONG border_height = (frame.bottom - frame.top) - client.bottom;
  const LONG width = std::min(available_width, std::lround(logical_width * scale) + border_width);
  const LONG height = std::min(available_height, std::lround(logical_height * scale) + border_height);
  return SetWindowPos(hwnd, nullptr, work.left + (available_width - width) / 2,
                      work.top + (available_height - height) / 2, width, height,
                      SWP_NOZORDER | SWP_NOACTIVATE) != 0;
}

// Estimate a standard titled window until the native frame can be measured.
inline slint::LogicalSize EstimateWindowsFrame(const slint::Window& window) {
  const HWND hwnd = window.win32_hwnd();
  const UINT dpi = hwnd ? GetDpiForWindow(hwnd) : GetDpiForSystem();
  RECT frame{};
  if (!dpi || !AdjustWindowRectExForDpi(&frame, WS_OVERLAPPEDWINDOW, FALSE,
                                        WS_EX_WINDOWEDGE, dpi))
    return slint::LogicalSize({16, 39});
  const float scale = static_cast<float>(dpi) / USER_DEFAULT_SCREEN_DPI;
  return slint::LogicalSize({(frame.right - frame.left) / scale,
                             (frame.bottom - frame.top) / scale});
}

inline slint::LogicalSize WindowsGalleryClientSize(const slint::Window& window,
                                                  slint::LogicalSize outer) {
  const auto frame = EstimateWindowsFrame(window);
  return slint::LogicalSize({outer.width - frame.width, outer.height - frame.height});
}
#endif

// Winit creates hidden native windows on a later event-loop turn. Wait for
// that window before applying geometry that depends on its frame or DPI.
inline bool NativeWindowReady([[maybe_unused]] const slint::Window& window) {
#if defined(_WIN32)
  return window.win32_hwnd() != nullptr;
#elif defined(__APPLE__)
  return window.appkit_view() != nullptr;
#else
  // Other backends accept initial geometry before show(); Wayland placement
  // is controlled by the compositor and must not wait for a mapped surface.
  return true;
#endif
}

}  // namespace crossdesk
