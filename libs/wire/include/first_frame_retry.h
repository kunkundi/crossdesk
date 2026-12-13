/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-08
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _FIRST_FRAME_RETRY_H_
#define _FIRST_FRAME_RETRY_H_

#include <algorithm>
#include <chrono>

namespace crossdesk {

// Poll on the session owner thread. Give the initial keyframe one second to
// arrive, then request at 2, 4 and at most 8 second intervals.
class FirstFrameRetry {
 public:
  using Clock = std::chrono::steady_clock;

  bool Due(bool waiting, Clock::time_point now) {
    if (!waiting) {
      *this = {};
    } else if (next_ == Clock::time_point{}) {
      next_ = now + delay_;
    } else if (now >= next_) {
      delay_ = std::min(delay_ * 2, std::chrono::seconds(8));
      next_ = now + delay_;
      return true;
    }
    return false;
  }

 private:
  Clock::time_point next_{};
  std::chrono::seconds delay_{1};
};

}  // namespace crossdesk

#endif
