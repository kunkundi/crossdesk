#ifndef CROSSDESK_CONNECTION_AUTH_STATE_H_
#define CROSSDESK_CONNECTION_AUTH_STATE_H_

#include <chrono>
#include <mutex>
#include <string_view>

#include <minirtc.h>
#include <nlohmann/json.hpp>

namespace crossdesk {

// One remote session's password prompt and server-requested retry delay.
// Signaling callbacks and the UI access a single synchronized snapshot.
class ConnectionAuthState {
 public:
  using Clock = std::chrono::steady_clock;
  struct Snapshot {
    bool password_required = false;
    bool validating = false;
    bool checking_delivery = false, received = false, unresponsive = false;
    bool incorrect_password = false;
    MiniRtcJoinFailureKind error = MiniRtcJoinFailureKindUnknown;
    int retry_after = 0;
  };

  bool Begin(std::string_view password, Clock::time_point now = Clock::now()) {
    std::lock_guard lock(mutex_);
    if (retry_at_ > now) return false;
    state_ = {};
    retry_at_ = {};
    state_.password_required = password.empty();
    state_.validating = !password.empty();
    return state_.validating;
  }

  MiniRtcJoinFailureKind Rejected(const nlohmann::json& reply,
                                  Clock::time_point now = Clock::now()) {
    const auto message = reply.dump();
    const auto failure = MiniRtcParseJoinFailure(message.data(), message.size());
    std::lock_guard lock(mutex_);
    state_ = {};
    state_.error = failure.kind;
    state_.unresponsive = reply.value("error_code", "") == "REMOTE_UNRESPONSIVE";
    state_.incorrect_password =
        failure.kind == MiniRtcJoinFailureKindAuthenticationFailed;
    state_.password_required =
        state_.incorrect_password ||
        failure.kind == MiniRtcJoinFailureKindPasswordRequired;
    retry_at_ = failure.retry_after > 0
                    ? now + std::chrono::seconds(failure.retry_after)
                    : Clock::time_point{};
    return failure.kind;
  }

  void Delivery(bool received) {
    std::lock_guard lock(mutex_);
    state_.checking_delivery = !received;
    state_.received = received;
  }

  void Complete() {
    std::lock_guard lock(mutex_);
    state_.validating = false;
  }

  Snapshot Get(Clock::time_point now = Clock::now()) const {
    std::lock_guard lock(mutex_);
    auto snapshot = state_;
    if (retry_at_ > now) {
      snapshot.retry_after = static_cast<int>(
          std::chrono::ceil<std::chrono::seconds>(retry_at_ - now).count());
    } else if (retry_at_ != Clock::time_point{} &&
               snapshot.error == MiniRtcJoinFailureKindThrottled) {
      // A cooldown ending permits a new password, never an automatic Join.
      snapshot.password_required = true;
    }
    return snapshot;
  }

 private:
  mutable std::mutex mutex_;
  Snapshot state_;
  Clock::time_point retry_at_{};
};

}  // namespace crossdesk

#endif
