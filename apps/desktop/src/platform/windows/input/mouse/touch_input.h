#ifndef CROSSDESK_WINDOWS_TOUCH_INPUT_H_
#define CROSSDESK_WINDOWS_TOUCH_INPUT_H_

#include <Windows.h>
#include <oleacc.h>

#include <cstdlib>

namespace crossdesk {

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
