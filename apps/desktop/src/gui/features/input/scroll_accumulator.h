/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SCROLL_ACCUMULATOR_H_
#define _SCROLL_ACCUMULATOR_H_

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>

#include <remote_action.h>

namespace crossdesk {

class ScrollAccumulator {
 public:
  using Clock = std::chrono::steady_clock;

  enum class Mode { Legacy, MacLines, Precise };

  static Mode SelectMode(bool pixel_input, bool precise_supported, HostPlatform platform) {
    if (pixel_input && precise_supported) return Mode::Precise;
#ifdef __APPLE__
    // A pixel event falling back to integer steps still needs the trackpad cap.
    if (!pixel_input && platform == HostPlatform::MacOS) return Mode::MacLines;
#else
    (void)platform;
#endif
    return Mode::Legacy;
  }

  int Consume(bool vertical, float delta, int percent, Clock::time_point now = Clock::now(),
              Mode mode = Mode::Legacy) {
    if (!std::isfinite(delta) || delta == 0) return 0;

    if (percent != sensitivity_percent_) {
      horizontal_ = {};
      vertical_ = {};
      sensitivity_percent_ = percent;
    }
    constexpr float kPixelsPerNotch = 60;
    auto& axis = vertical ? vertical_ : horizontal_;
    if (mode != axis.mode) {
      axis = {};
      axis.mode = mode;
    }
    const bool new_gesture =
        !axis.last_event ||
        now - *axis.last_event >= std::chrono::milliseconds(200);
    axis.last_event = now;
    if (mode == Mode::Precise) {
      // One notch is 60 Slint logical pixels and 120 Windows wheel units.
      if (new_gesture || axis.remainder * delta < 0) axis.remainder = 0;
      const double units = axis.remainder +
          static_cast<double>(delta) * (120.0 / kPixelsPerNotch) * percent / 100.0;
      const double bounded = std::clamp(units, double(INT16_MIN), double(INT16_MAX));
      const int whole_units = static_cast<int>(bounded);
      axis.remainder = bounded - whole_units;
      return whole_units;
    }
    // Slint's winit backend represents a wheel notch as 60 logical pixels.
#if defined(_WIN32) || defined(__APPLE__)
    const bool whole_notch = std::abs(delta) >= kPixelsPerNotch;
    if (mode != Mode::MacLines)
      delta = std::clamp(delta, -kPixelsPerNotch, kPixelsPerNotch);
#if defined(__APPLE__)
    // Give short gestures a first step without shrinking accelerated line events.
    if (new_gesture && !whole_notch) delta = std::copysign(kPixelsPerNotch, delta);
#endif
#else
    // These controllers historically send one notch per scroll event.
    const bool whole_notch = true;
    delta = std::copysign(kPixelsPerNotch, delta);
#endif
    // Retain fractional output between isolated physical clicks at low gain.
    // Pixel gestures still start fresh after a pause.
    const bool carry_notches = percent != 100 && whole_notch && axis.last_whole_notch;
    if (axis.remainder * delta < 0 || (new_gesture && !carry_notches))
      axis.remainder = 0;
    axis.last_whole_notch = whole_notch;
    constexpr double units_per_notch = kPixelsPerNotch * 100;
    axis.remainder += static_cast<double>(delta) * percent;
    // Bound the scaled value before narrowing. Discard excess instead of
    // replaying it on the next event.
    constexpr double limit = kMaxWheelSteps * units_per_notch;
    axis.remainder = std::clamp(axis.remainder, -limit, limit);
    const int steps = static_cast<int>(axis.remainder / units_per_notch);
    axis.remainder -= steps * units_per_notch;
    return steps;
  }

 private:
  struct Axis {
    double remainder = 0;
    std::optional<Clock::time_point> last_event;
    bool last_whole_notch = false;
    Mode mode = Mode::Legacy;
  };
  int sensitivity_percent_ = 100;
  Axis horizontal_;
  Axis vertical_;
};

}  // namespace crossdesk

#endif
