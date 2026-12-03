#ifndef CROSSDESK_RELATIVE_POINTER_MOTION_H_
#define CROSSDESK_RELATIVE_POINTER_MOTION_H_

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

#include <remote_action.h>

namespace crossdesk {

// Preserve subpixel motion at low sensitivity: the host injects integer deltas.
class RelativePointerMotion {
 public:
  std::optional<std::pair<float, float>> Update(float dx, float dy, int percent) {
    if (!std::isfinite(dx) || !std::isfinite(dy) || percent <= 0) return std::nullopt;
    // Keep hundredths of a pixel so an integer raw sample at 10% does not
    // accumulate floating-point rounding error from repeatedly adding 0.1.
    const double limit = double(kMaxRelativeMouseDelta) * 100;
    x_ = std::clamp(x_ + double(dx) * percent, -limit, limit);
    y_ = std::clamp(y_ + double(dy) * percent, -limit, limit);
    const float x = static_cast<float>(std::trunc(x_ / 100));
    const float y = static_cast<float>(std::trunc(y_ / 100));
    x_ -= double(x) * 100;
    y_ -= double(y) * 100;
    if (x == 0 && y == 0) return std::nullopt;
    return std::pair{x, y};
  }

 private:
  double x_ = 0, y_ = 0;
};

}  // namespace crossdesk

#endif
