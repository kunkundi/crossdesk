/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-05
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DEBUG_LOG_TAP_TRIGGER_H_
#define _DEBUG_LOG_TAP_TRIGGER_H_

#include <chrono>

namespace crossdesk::about {

class DebugLogTapTrigger {
 public:
  using Clock = std::chrono::steady_clock;

  static constexpr int kRequiredTaps = 5;
  static constexpr int kHintThresholdTaps = 3;
  static constexpr auto kTapWindow = std::chrono::seconds(3);

  struct TapResult {
    bool toggled = false;
    int remaining_taps = 0;
  };

  TapResult OnTap(Clock::time_point now) {
    if (tap_count_ > 0 &&
        (now < first_tap_time_ || now - first_tap_time_ > kTapWindow)) {
      Reset();
    }
    if (tap_count_ == 0) {
      first_tap_time_ = now;
    }
    ++tap_count_;
    if (tap_count_ >= kRequiredTaps) {
      Reset();
      return {true, 0};
    }
    if (tap_count_ >= kHintThresholdTaps) {
      return {false, kRequiredTaps - tap_count_};
    }
    return {false, 0};
  }

  void Reset() {
    tap_count_ = 0;
    first_tap_time_ = Clock::time_point{};
  }

  int tap_count() const { return tap_count_; }

 private:
  int tap_count_ = 0;
  Clock::time_point first_tap_time_{};
};

}  // namespace crossdesk::about

#endif
