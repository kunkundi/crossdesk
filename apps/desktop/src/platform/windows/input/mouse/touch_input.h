#ifndef CROSSDESK_WINDOWS_TOUCH_INPUT_H_
#define CROSSDESK_WINDOWS_TOUCH_INPUT_H_

#include <Windows.h>
#include <oleacc.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string_view>

namespace crossdesk {

inline LONG TouchContactRadius(int icon_size) {
  return (std::max)(4, icon_size / 6);
}

// Derive the rectangle and pressure from the final injected frame. Both the
// position of a snapped tap and the flags of a last drag update can change.
inline void SetTouchContactArea(POINTER_TOUCH_INFO& touch, LONG radius) {
  const auto& pt = touch.pointerInfo.ptPixelLocation;
  touch.touchFlags = TOUCH_FLAG_NONE;
  touch.touchMask = TOUCH_MASK_CONTACTAREA | TOUCH_MASK_ORIENTATION | TOUCH_MASK_PRESSURE;
  touch.rcContact = {pt.x - radius, pt.y - radius, pt.x + radius, pt.y + radius};
  touch.orientation = 90;
  touch.pressure = (touch.pointerInfo.pointerFlags & POINTER_FLAG_INCONTACT) ? 512 : 0;
}

inline bool WithinTouchThreshold(POINT point, POINT origin, SIZE threshold) {
  return std::abs(point.x - origin.x) <= threshold.cx &&
         std::abs(point.y - origin.y) <= threshold.cy;
}

// Small movements can exceed the mouse drag threshold while Windows still
// recognizes a press and hold. Wait for a full contact width before deciding.
enum class TouchDragStart { pending, direct, after_hold };

inline TouchDragStart ClassifyTouchDrag(POINT point, POINT origin, LONG radius,
                                        std::chrono::steady_clock::duration elapsed) {
  // Account for diagonal movement before Windows emits a right-button event.
  const auto distance = std::hypot(double(point.x) - origin.x, double(point.y) - origin.y);
  if (distance <= 2 * radius - 1) return TouchDragStart::pending;
  return elapsed >= std::chrono::milliseconds(350) ? TouchDragStart::after_hold
                                                   : TouchDragStart::direct;
}

// These Win32 controls promote a held finger to a right-button drag.
// Custom clients (web pages, canvases, document views) need one continuous
// native touch stream so their own gesture recognizers can finish the drag.
inline bool IsMouseDragControl(std::wstring_view name) {
  return name == L"SysListView32" || name == L"SysTreeView32" ||
         name == L"ScrollBar" || name == L"msctls_trackbar32";
}

// Only forgive a near miss on the background. Never steal another icon
// or turn a failed accessibility hit test into a double-tap.
inline bool ShouldSnapDesktopTap(LONG icon, LONG previous_icon, POINT point,
                                 POINT previous, SIZE threshold) {
  return previous_icon > CHILDID_SELF &&
         (icon == previous_icon ||
          (icon == CHILDID_SELF && WithinTouchThreshold(point, previous, threshold)));
}

}  // namespace crossdesk

#endif  // CROSSDESK_WINDOWS_TOUCH_INPUT_H_
