/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-15
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _POINTER_H_
#define _POINTER_H_

#include <array>
#include <utility>

namespace crossdesk::harmony::desktop {
// Preserve each button's last position. Cancellation/focus loss must release
// every held button, while merely leaving the surface must preserve a drag.
class PointerState {
  // ArkUI bridge order: left, right, middle, back, forward. SDL swaps the
  // right and middle slots in the state returned by SDL_GetMouseState.
  static constexpr std::array<unsigned, 5> kMasks{1, 4, 2, 8, 16};
  unsigned pressed_ = 0;
  float x_ = 0, y_ = 0;
 public:
  void Update(int kind, int button, float x, float y) {
    x_ = x; y_ = y;
    if (button < 0 || static_cast<unsigned>(button) >= kMasks.size()) return;
    if (kind == 0) pressed_ |= kMasks[button];
    if (kind == 1) pressed_ &= ~kMasks[button];
  }
  unsigned Buttons() const { return pressed_; }
  template<class Release> void Cancel(Release release) {
    const auto pressed = std::exchange(pressed_, 0u);
    for (unsigned i = 0; i < kMasks.size(); ++i)
      if (pressed & kMasks[i]) release(i, x_, y_);
  }
};
}

#endif
