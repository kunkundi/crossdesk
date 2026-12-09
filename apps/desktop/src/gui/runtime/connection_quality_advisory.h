#ifndef CROSSDESK_CONNECTION_QUALITY_ADVISORY_H_
#define CROSSDESK_CONNECTION_QUALITY_ADVISORY_H_

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>

namespace crossdesk::gui_detail {

// UI-only advisory. This state never feeds video adaptation or transport QoS.
class ConnectionQualityAdvisory {
 public:
  using Clock = std::chrono::steady_clock;

  static constexpr int kPoorRttMs = 300;
  static constexpr int kRecoveredRttMs = 200;
  static constexpr float kPoorVideoLoss = 0.05f;
  static constexpr float kRecoveredVideoLoss = 0.02f;
  static constexpr unsigned kSamplesToEnter = 3;
  static constexpr unsigned kSamplesToRecover = 3;
  static constexpr auto kFreshFor = std::chrono::seconds(3);

  void Update(double rtt_ms, float video_loss,
              Clock::time_point now = Clock::now()) {
    if (!std::isfinite(video_loss) || video_loss < 0 || video_loss > 1 ||
        !std::isfinite(rtt_ms) || rtt_ms < -1 || rtt_ms > 10000)
      return;
    std::lock_guard lock(mutex_);
    if (last_update_ != Clock::time_point{} && now <= last_update_) return;
    if (last_update_ != Clock::time_point{} && now - last_update_ > kFreshFor)
      ResetState();
    last_update_ = now;

    const bool poor = video_loss >= kPoorVideoLoss || rtt_ms >= kPoorRttMs;
    const bool recovered = video_loss <= kRecoveredVideoLoss &&
        (rtt_ms < 0 || rtt_ms <= kRecoveredRttMs);
    if (poor) {
      good_samples_ = 0;
      bad_samples_ = (std::min)(bad_samples_ + 1, kSamplesToEnter);
      if (bad_samples_ >= kSamplesToEnter) poor_ = true;
    } else if (recovered) {
      bad_samples_ = 0;
      good_samples_ = (std::min)(good_samples_ + 1, kSamplesToRecover);
      if (good_samples_ >= kSamplesToRecover) poor_ = false;
    } else {
      bad_samples_ = 0;
      good_samples_ = 0;
    }
  }

  bool IsPoor(Clock::time_point now = Clock::now()) const {
    std::lock_guard lock(mutex_);
    return poor_ && last_update_ != Clock::time_point{} &&
           now >= last_update_ && now - last_update_ < kFreshFor;
  }

  void Reset() {
    std::lock_guard lock(mutex_);
    ResetState();
  }

 private:
  void ResetState() {
    poor_ = false;
    bad_samples_ = 0;
    good_samples_ = 0;
    last_update_ = {};
  }

  mutable std::mutex mutex_;
  bool poor_ = false;
  unsigned bad_samples_ = 0;
  unsigned good_samples_ = 0;
  Clock::time_point last_update_{};
};

}  // namespace crossdesk::gui_detail

#endif
