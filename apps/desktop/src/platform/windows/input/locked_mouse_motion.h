/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-03
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _LOCKED_MOUSE_MOTION_H_
#define _LOCKED_MOUSE_MOTION_H_

#include <windows.h>
#include <remote_action.h>

#include <algorithm>
#include <cmath>

#include "../windows_thread_dpi.h"

namespace crossdesk {

// A fullscreen clip can still be a menu. Only a hidden pointer confined to
// one physical pixel (including Unity's zero-size clip) requests displacement.
inline HWND GetLockedMouseWindow(POINT& anchor) {
  ScopedWindowsPhysicalCoordinates coordinates;
  RECT clip{};
  if (!GetClipCursor(&clip) || clip.right - clip.left > 1 ||
      clip.bottom - clip.top > 1)
    return nullptr;
  CURSORINFO cursor{sizeof(CURSORINFO)};
  if (!GetCursorInfo(&cursor) || (cursor.flags & (CURSOR_SHOWING | CURSOR_SUPPRESSED)))
    return nullptr;
  anchor = {clip.left, clip.top};
  return GetForegroundWindow();
}

struct LockedMouseMotion {
  HWND window = nullptr;
  RECT bounds{};
  POINT previous{};

  Mouse Translate(const Mouse& mouse, HWND foreground, const RECT& current_bounds) {
    const LONG width = current_bounds.right - current_bounds.left;
    const LONG height = current_bounds.bottom - current_bounds.top;
    const POINT point{
        std::lround(std::clamp(mouse.x, 0.f, 1.f) * (width - 1)),
        std::lround(std::clamp(mouse.y, 0.f, 1.f) * (height - 1))};
    Mouse result{0, 0, mouse.s, mouse.flag, true, 0, 0, mouse.wheel_delta};
    if (mouse.flag == MouseFlag::move && window == foreground &&
        EqualRect(&bounds, &current_bounds)) {
      result.dx = static_cast<float>(point.x - previous.x);
      result.dy = static_cast<float>(point.y - previous.y);
    }
    window = foreground;
    bounds = current_bounds;
    previous = point;
    return result;
  }
};

}  // namespace crossdesk

#endif
