#pragma once

#include <cstdint>
#include <optional>

namespace crossdesk {

// Frontend state for the authenticated Windows host IPC. A request does not
// change the confirmed policy. After an interrupted request, suppress the
// detached ID viewer fallback until we hear the actual host state again.
class HostIpPolicy {
 public:
  bool Ready() const { return attached_state_.has_value() && !target_; }
  bool Pending() const { return target_.has_value(); }
  bool HasReport() const { return reported_; }
  bool ConfirmedOnly() const { return attached_state_.value_or(false) && !target_; }
  bool SavedOnly(bool fallback) const { return last_report_.value_or(fallback); }
  bool BlocksIdViewer(bool saved_only) const {
    return target_ || uncertain_ || SavedOnly(saved_only);
  }

  std::optional<uint64_t> Begin(bool only) {
    if (!Ready() || attached_state_ == only) return std::nullopt;
    target_ = only;
    return ++request_;
  }

  void Report(std::optional<bool> only) {
    reported_ = true;
    attached_state_ = only;
    if (!only) {  // The host has committed, but is still closing ID peers.
      uncertain_ = true;
      return;
    }
    last_report_ = only;
    if (target_ == only) target_.reset();
    uncertain_ = false;
  }

  bool Reject(uint64_t request) {
    if (!target_ || request != request_) return false;
    target_.reset();
    return true;
  }

  bool Detach() {
    const bool interrupted = Pending();
    uncertain_ |= interrupted;
    target_.reset();
    attached_state_.reset();
    reported_ = false;
    return interrupted;
  }

 private:
  std::optional<bool> target_, attached_state_, last_report_;
  bool uncertain_ = false, reported_ = false;
  uint64_t request_ = 0;
};

}  // namespace crossdesk
