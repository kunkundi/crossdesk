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

  static Mode SelectMode([[maybe_unused]] bool pixel_input, bool precise_supported,
                         [[maybe_unused]] HostPlatform platform) {
#ifdef _WIN32
    // winit reports even high-resolution Windows wheel input as fractional lines.
    return precise_supported ? Mode::Precise : Mode::Legacy;
#else
    if (pixel_input && precise_supported) return Mode::Precise;
#ifdef __APPLE__
    // A pixel event falling back to integer steps still needs the trackpad cap.
    if (!pixel_input && platform == HostPlatform::MacOS) return Mode::MacLines;
#endif
    return Mode::Legacy;
#endif
  }

  int Consume(bool vertical, float delta, int percent,
              [[maybe_unused]] Clock::time_point now = Clock::now(), Mode mode = Mode::Legacy) {
    if (!std::isfinite(delta) || delta == 0) return 0;

    if (percent != sensitivity_percent_) {
      horizontal_ = {};
      vertical_ = {};
      sensitivity_percent_ = percent;
    }
    constexpr float kPixelsPerNotch = 60;
    constexpr double kWheelUnitsPerNotch = 120;
    auto& axis = vertical ? vertical_ : horizontal_;
    if (mode != axis.mode) {
      axis = {};
      axis.mode = mode;
    }
    if (axis.remainder * delta < 0) axis.remainder = 0;
#ifdef _WIN32
    // Undo winit's division by 120 and Slint's scaling by 60 before applying
    // sensitivity. Keep hundredths of a wheel unit across same-direction pauses.
    const double units = std::round(delta * (kWheelUnitsPerNotch / kPixelsPerNotch));
    if (mode == Mode::Precise)
      return axis.Accumulate(units * percent, 100, INT16_MIN, INT16_MAX);
    return axis.Accumulate(units * percent, kWheelUnitsPerNotch * 100,
                           -kMaxWheelSteps, kMaxWheelSteps);
#else
    const bool new_gesture =
        !axis.last_event ||
        now - *axis.last_event >= std::chrono::milliseconds(200);
    axis.last_event = now;
    if (mode == Mode::Precise) {
      if (new_gesture) axis.remainder = 0;
      const double units = delta * (kWheelUnitsPerNotch / kPixelsPerNotch) * percent / 100.0;
      return axis.Accumulate(units, 1, INT16_MIN, INT16_MAX);
    }
#ifdef __APPLE__
    const bool whole_notch = std::abs(delta) >= kPixelsPerNotch;
    if (mode != Mode::MacLines)
      delta = std::clamp(delta, -kPixelsPerNotch, kPixelsPerNotch);
    // Give short gestures a first step without shrinking accelerated line events.
    if (new_gesture && !whole_notch) delta = std::copysign(kPixelsPerNotch, delta);
#else
    // These controllers historically send one notch per scroll event.
    const bool whole_notch = true;
    delta = std::copysign(kPixelsPerNotch, delta);
#endif
    // Native line events can leave a fractional step even at 100% sensitivity.
    const bool carry_across_pause = mode == Mode::MacLines ||
        (percent != 100 && whole_notch && axis.last_whole_notch);
    if (new_gesture && !carry_across_pause) axis.remainder = 0;
    axis.last_whole_notch = whole_notch;
    return axis.Accumulate(static_cast<double>(delta) * percent, kPixelsPerNotch * 100,
                           -kMaxWheelSteps, kMaxWheelSteps);
#endif
  }

 private:
  struct Axis {
    int Accumulate(double delta, double units_per_step, int minimum, int maximum) {
      // Clamp before narrowing and discard excess so it cannot replay later.
      const double bounded = std::clamp(remainder + delta, minimum * units_per_step,
                                        maximum * units_per_step);
      const int steps = static_cast<int>(bounded / units_per_step);
      remainder = bounded - steps * units_per_step;
      return steps;
    }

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
