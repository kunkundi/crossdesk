#ifndef CROSSDESK_DISPLAY_SUBSCRIPTION_RETRY_H_
#define CROSSDESK_DISPLAY_SUBSCRIPTION_RETRY_H_

#include <algorithm>
#include <chrono>

namespace crossdesk::gui_detail {

class DisplaySubscriptionRetry {
 public:
  using Clock = std::chrono::steady_clock;

  static constexpr auto kFirstFrameTimeout = std::chrono::seconds(4);
  static constexpr auto kInitialRetryDelay = std::chrono::seconds(1);
  static constexpr auto kMaximumRetryDelay = std::chrono::seconds(16);

  void OnSubscribed(Clock::time_point now) {
    active_ = true;
    subscription_at_ = now;
    retry_at_ = now + kFirstFrameTimeout;
    retry_delay_ = kInitialRetryDelay;
  }

  bool RetryDue(Clock::time_point now, Clock::time_point last_frame) {
    if (!active_) return false;
    if (last_frame > subscription_at_) {
      subscription_at_ = last_frame;
      retry_at_ = last_frame + kFirstFrameTimeout;
      retry_delay_ = kInitialRetryDelay;
      return false;
    }
    return now >= retry_at_;
  }

  void OnRetrySent(Clock::time_point now) {
    subscription_at_ = now;
    retry_at_ = now + retry_delay_;
    retry_delay_ = std::min(retry_delay_ * 2, kMaximumRetryDelay);
  }

  void Reset() {
    active_ = false;
    subscription_at_ = {};
    retry_at_ = {};
    retry_delay_ = kInitialRetryDelay;
  }

 private:
  bool active_ = false;
  Clock::time_point subscription_at_{};
  Clock::time_point retry_at_{};
  std::chrono::seconds retry_delay_ = kInitialRetryDelay;
};

}  // namespace crossdesk::gui_detail

#endif
