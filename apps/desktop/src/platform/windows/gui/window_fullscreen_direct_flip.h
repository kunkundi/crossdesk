#ifndef _WINDOW_FULLSCREEN_DIRECT_FLIP_H_
#define _WINDOW_FULLSCREEN_DIRECT_FLIP_H_

#include <windows.h>

#include <vector>

namespace crossdesk {

namespace detail {

struct OtherMonitorRects {
  HMONITOR current = nullptr;
  std::vector<RECT> others;
};

inline BOOL CALLBACK CollectOtherMonitorsProc(HMONITOR monitor, HDC,
                                              LPRECT rect, LPARAM data) {
  auto* state = reinterpret_cast<OtherMonitorRects*>(data);
  if (state && rect && monitor != state->current) {
    state->others.push_back(*rect);
  }
  return TRUE;
}

inline bool RectIntersectsAny(const RECT& candidate,
                              const std::vector<RECT>& rects) {
  for (const RECT& other : rects) {
    RECT overlap{};
    if (IntersectRect(&overlap, &candidate, &other)) {
      return true;
    }
  }
  return false;
}

}  // namespace detail

// On Windows, a borderless WGL OpenGL window whose bounds exactly match its
// monitor can trigger WGL direct-flip / fullscreen optimizations, causing
// covering UI (Alt+Tab, Start menu, taskbar, or other windows) to flicker
// whenever SwapBuffers runs.
//
// Shrinking the window to mon_h - 1 breaks Windows Shell's fullscreen taskbar
// hiding (raising Shell_TrayWnd on Alt+Tab). Expanding by 1px along an outer
// monitor edge that has no adjacent display keeps the monitor fully covered
// (so Windows Shell continues to hide the taskbar cleanly) while avoiding the
// exact-monitor-bounds WGL direct-flip heuristic and preventing any bleed onto
// neighboring monitors.
inline void AvoidWindowsFullscreenDirectFlip(HWND hwnd) {
  if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
    return;
  }

  HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
  if (!monitor) return;

  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  if (!GetMonitorInfoW(monitor, &mi)) return;

  const RECT& mon = mi.rcMonitor;
  const LONG mon_w = mon.right - mon.left;
  const LONG mon_h = mon.bottom - mon.top;
  if (mon_w <= 0 || mon_h <= 0) return;

  RECT wr{};
  if (!GetWindowRect(hwnd, &wr)) return;
  // Only adjust when the window currently matches the exact monitor rect.
  // Once expanded by 1px, subsequent ticks take this fast path with no work.
  if (wr.left != mon.left || wr.top != mon.top || wr.right != mon.right ||
      wr.bottom != mon.bottom) {
    return;
  }

  detail::OtherMonitorRects neighbors{monitor, {}};
  if (!EnumDisplayMonitors(nullptr, nullptr, detail::CollectOtherMonitorsProc,
                           reinterpret_cast<LPARAM>(&neighbors))) {
    return;
  }

  struct Candidate {
    RECT strip;
    LONG x;
    LONG y;
    LONG w;
    LONG h;
  };
  // Prefer extending bottom or right first so the window's top-left origin
  // stays aligned with the monitor origin.
  const Candidate candidates[] = {
      {{mon.left, mon.bottom, mon.right, mon.bottom + 1},
       mon.left, mon.top, mon_w, mon_h + 1},
      {{mon.right, mon.top, mon.right + 1, mon.bottom},
       mon.left, mon.top, mon_w + 1, mon_h},
      {{mon.left, mon.top - 1, mon.right, mon.top},
       mon.left, mon.top - 1, mon_w, mon_h + 1},
      {{mon.left - 1, mon.top, mon.left, mon.bottom},
       mon.left - 1, mon.top, mon_w + 1, mon_h},
  };

  constexpr UINT kFlags =
      SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING;
  for (const Candidate& c : candidates) {
    if (!detail::RectIntersectsAny(c.strip, neighbors.others)) {
      SetWindowPos(hwnd, nullptr, static_cast<int>(c.x), static_cast<int>(c.y),
                   static_cast<int>(c.w), static_cast<int>(c.h), kFlags);
      return;
    }
  }
}

}  // namespace crossdesk

#endif
