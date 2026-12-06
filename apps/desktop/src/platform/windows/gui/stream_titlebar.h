/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _STREAM_TITLEBAR_H_
#define _STREAM_TITLEBAR_H_

#include <windows.h>

namespace crossdesk {

// Let the tabs occupy the caption while retaining the native resize frame.
// Winit's undecorated OpenGL window can disagree with Win32 hit coordinates.
inline bool ConfigureWindowsStreamTitlebar(HWND window) {
  if (!window) return false;
  const auto style = GetWindowLongPtrW(window, GWL_STYLE);
  if (!(style & WS_THICKFRAME)) return false;
  if (!(style & WS_CAPTION)) return true;
  if (!SetWindowLongPtrW(window, GWL_STYLE, style & ~WS_CAPTION)) return false;
  constexpr UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                         SWP_NOACTIVATE | SWP_FRAMECHANGED;
  if (SetWindowPos(window, nullptr, 0, 0, 0, 0, flags)) return true;
  SetWindowLongPtrW(window, GWL_STYLE, style);
  SetWindowPos(window, nullptr, 0, 0, 0, 0, flags);
  return false;
}

}  // namespace crossdesk

#endif
