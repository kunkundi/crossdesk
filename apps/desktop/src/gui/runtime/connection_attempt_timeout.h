#ifndef CROSSDESK_CONNECTION_ATTEMPT_TIMEOUT_H_
#define CROSSDESK_CONNECTION_ATTEMPT_TIMEOUT_H_

#include <chrono>
#include <mutex>

namespace crossdesk {

// The UI arms and expires the deadline. MiniRTC callbacks advance or finish it.
class ConnectionAttemptTimeout {
 public:
  using Clock = std::chrono::steady_clock;
  static constexpr auto kWait = std::chrono::seconds(30);

  void Arm(Clock::time_point now = Clock::now()) {
    std::lock_guard lock(mutex_);
    if (phase_ != Phase::Idle) return;
    phase_ = signal_connected_ ? Phase::Offer : Phase::Login;
    deadline_ = now + kWait;
  }

  void SetSignalConnected(bool connected, Clock::time_point now = Clock::now()) {
    std::lock_guard lock(mutex_);
    signal_connected_ = connected;
    if (connected && phase_ == Phase::Login) {
      phase_ = Phase::Offer;
      deadline_ = now + kWait;
    }
  }

  bool Finish() {
    std::lock_guard lock(mutex_);
    if (phase_ == Phase::Expired) return false;
    phase_ = Phase::Idle;
    return true;
  }

  bool Expire(Clock::time_point now = Clock::now()) {
    std::lock_guard lock(mutex_);
    if ((phase_ != Phase::Login && phase_ != Phase::Offer) || now < deadline_)
      return false;
    phase_ = Phase::Expired;
    return true;
  }

 private:
  enum class Phase { Idle, Login, Offer, Expired };

  std::mutex mutex_;
  Phase phase_ = Phase::Idle;
  bool signal_connected_ = false;
  Clock::time_point deadline_{};
};

}  // namespace crossdesk

#endif
