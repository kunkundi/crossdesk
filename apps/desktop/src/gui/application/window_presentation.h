#pragma once

#include <slint.h>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace crossdesk {

#if defined(_WIN32)
// The resizable DeskHub window uses winit's standard overlapped frame.
inline slint::LogicalSize WindowsGalleryClientSize(const slint::Window& window,
                                                  slint::LogicalSize outer) {
  const HWND hwnd = window.win32_hwnd();
  const UINT dpi = hwnd ? GetDpiForWindow(hwnd) : GetDpiForSystem();
  RECT frame{};
  if (dpi && AdjustWindowRectExForDpi(&frame, WS_OVERLAPPEDWINDOW, FALSE,
                                      WS_EX_WINDOWEDGE, dpi)) {
    const float scale = static_cast<float>(dpi) / USER_DEFAULT_SCREEN_DPI;
    outer.width -= static_cast<float>(frame.right - frame.left) / scale;
    outer.height -= static_cast<float>(frame.bottom - frame.top) / scale;
  }
  return outer;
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
