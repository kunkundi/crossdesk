/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-03
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _RELATIVE_MOUSE_MOTION_H_
#define _RELATIVE_MOUSE_MOTION_H_

#include <remote_action.h>

#include <algorithm>
#include <cmath>

namespace crossdesk {

class RelativeMouseMotion {
 public:
  Mouse Move(float dx, float dy) {
    return {0, 0, 0, MouseFlag::move, true,
            Quantize(dx, remainder_x_), Quantize(dy, remainder_y_)};
  }

 private:
  static float Quantize(float delta, float& remainder) {
    const float value = std::clamp(delta + remainder, -kMaxRelativeMouseDelta,
                                   kMaxRelativeMouseDelta);
    // Truncating keeps a stationary axis quiet even at half a pixel.
    const float whole = std::trunc(value);
    remainder = value - whole;
    return whole;
  }

  float remainder_x_ = 0;
  float remainder_y_ = 0;
};

}  // namespace crossdesk

#endif
