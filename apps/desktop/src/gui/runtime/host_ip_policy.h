/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-02
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _HOST_IP_POLICY_H_
#define _HOST_IP_POLICY_H_

#include <cstdint>
#include <optional>

namespace crossdesk {

// Frontend state for the authenticated Windows host IPC. A request does not
// change the confirmed policy. After an interrupted request, suppress the
// detached ID viewer fallback until we hear the actual host state again.
class HostIpPolicy {
 public:
  bool Ready() const {
    return state_ != State::Detached && state_ != State::Draining && !Pending();
  }
  bool Pending() const { return target_.has_value(); }
  bool HasReport() const { return state_ != State::Detached; }
  bool ConfirmedOnly() const { return state_ == State::IpOnly && !Pending(); }
  bool BlocksIdViewer(bool committed_only) const {
    return (Pending() && (*target_ || state_ != State::IdAllowed)) || uncertain_ || committed_only;
  }

  std::optional<uint64_t> Begin(bool only, bool enable_ip) {
    if (!Ready()) return std::nullopt;
    target_ = only;
    target_ip_enabled_ = enable_ip;
    return ++request_;
  }

  void Report(std::optional<bool> stopped, bool cleanup_failed, std::optional<bool> enable_ip) {
    if (stopped) state_ = *stopped ? State::IpOnly : State::IdAllowed;
    else state_ = cleanup_failed ? State::Failed : State::Draining;
    // A failed drain still has a durable IP-only policy. Allow an explicit restore.
    if (state_ != State::Draining && target_ == stopped.value_or(true) &&
        enable_ip == target_ip_enabled_) target_.reset();
    uncertain_ = false;
  }

  bool Reject(uint64_t request) {
    if (!target_ || request != request_) return false;
    target_.reset();
    return true;
  }

  bool Detach() {
    const bool interrupted = Pending();
    uncertain_ |= interrupted && (*target_ || state_ != State::IdAllowed);
    target_.reset();
    state_ = State::Detached;
    return interrupted;
  }

 private:
  enum class State { Detached, IdAllowed, Draining, IpOnly, Failed };
  State state_ = State::Detached;
  std::optional<bool> target_;
  bool target_ip_enabled_ = true;
  bool uncertain_ = false;
  uint64_t request_ = 0;
};

}  // namespace crossdesk

#endif
