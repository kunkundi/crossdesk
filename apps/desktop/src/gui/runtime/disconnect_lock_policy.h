/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-25
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISCONNECT_LOCK_POLICY_H_
#define _DISCONNECT_LOCK_POLICY_H_

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>

namespace crossdesk {

// Guarded by GuiRuntime's connection_status_mutex_. Only incoming sessions
// that reached Connected can request a lock; terminal callbacks may repeat.
class DisconnectLockPolicy {
 public:
  void Connected(const std::string& remote_id) {
    controllers_.insert(remote_id);
    pending_ = false;
  }

  void Disconnected(const std::string& remote_id, bool enabled) {
    if (controllers_.erase(remote_id) && controllers_.empty() && enabled)
      pending_ = true;
  }

  bool HasMultipleControllers() const { return controllers_.size() > 1; }
  bool IsOnlyController(const std::string& id) const {
    return controllers_.size() == 1 && controllers_.contains(id);
  }

  bool TakeRequest(bool enabled) {
    return std::exchange(pending_, false) && enabled && controllers_.empty();
  }

 private:
  std::unordered_set<std::string> controllers_;
  bool pending_ = false;
};

// Controller side. The session mutex serializes replies, disconnects and the UI.
struct DisconnectLockRequest {
  using Clock = std::chrono::steady_clock;
  uint32_t id = 0;
  Clock::time_point deadline;
  std::optional<bool> result;

  void Begin(uint32_t request, Clock::time_point now = Clock::now()) {
    id = request;
    deadline = now + std::chrono::seconds(10);
    result.reset();
  }

  void Complete(uint32_t request, bool accepted, Clock::time_point now = Clock::now()) {
    if (id && id == request && !result.has_value() && now < deadline) result = accepted;
  }

  std::optional<bool> TakeResult(Clock::time_point now = Clock::now()) {
    if (!id || (!result.has_value() && now < deadline)) return std::nullopt;
    id = 0;
    return std::exchange(result, std::nullopt).value_or(false);
  }
};

}  // namespace crossdesk

#endif
