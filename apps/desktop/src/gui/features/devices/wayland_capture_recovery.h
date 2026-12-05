/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WAYLAND_CAPTURE_RECOVERY_H_
#define _WAYLAND_CAPTURE_RECOVERY_H_

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "device_controller.h"
#include "features/input/remote_input_dispatcher.h"
#include "native_touch_session.h"

namespace crossdesk {

// Tracks Wayland portal failure suppression per controller connection
// generation so that:
// 1. A fast disconnect + reconnect (even with the same remote_id before the
//    UI loop polls the portal failure) gets a fresh generation and recovers.
// 2. When multiple controllers share a session and one disconnects after an
//    unexpected portal stop, the remaining blocked controllers do not spuriously
//    trigger another portal authorization prompt.
class WaylandCaptureRetryGate {
 public:
  void OnControllerConnected(const std::string& id) {
    if (id.empty()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    active_generations_[id] = next_generation_++;
    blocked_controllers_.erase(id);
  }

  void OnControllerDisconnected(const std::string& id) {
    if (id.empty()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    active_generations_.erase(id);
    blocked_controllers_.erase(id);
  }

  void OnCaptureStarted(const std::vector<std::string>& controllers) {
    std::lock_guard<std::mutex> lock(mutex_);
    blocked_controllers_.clear();
    RecordSessionControllersLocked(controllers);
  }

  void OnPortalRunning(const std::vector<std::string>& controllers) {
    std::lock_guard<std::mutex> lock(mutex_);
    RecordSessionControllersLocked(controllers);
  }

  void OnUnexpectedPortalStop(const std::vector<std::string>& controllers) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& id : controllers) {
      const auto active = active_generations_.find(id);
      const auto seen = session_controllers_.find(id);
      if (active != active_generations_.end() &&
          seen != session_controllers_.end() &&
          active->second == seen->second) {
        blocked_controllers_[id] = active->second;
      }
    }
    session_controllers_.clear();
  }

  bool HasUnblockedController(const std::vector<std::string>& controllers) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& id : controllers) {
      const auto active = active_generations_.find(id);
      if (active == active_generations_.end()) continue;
      const auto blocked = blocked_controllers_.find(id);
      if (blocked == blocked_controllers_.end() ||
          blocked->second != active->second) {
        return true;
      }
    }
    return false;
  }

  void OnCaptureStopped() {
    std::lock_guard<std::mutex> lock(mutex_);
    session_controllers_.clear();
  }

  void Reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    active_generations_.clear();
    session_controllers_.clear();
    blocked_controllers_.clear();
  }

 private:
  void RecordSessionControllersLocked(
      const std::vector<std::string>& controllers) {
    session_controllers_.clear();
    for (const auto& id : controllers) {
      const auto active = active_generations_.find(id);
      if (active != active_generations_.end()) {
        session_controllers_[id] = active->second;
      }
    }
  }

  mutable std::mutex mutex_;
  uint64_t next_generation_ = 1;
  std::unordered_map<std::string, uint64_t> active_generations_;
  std::unordered_map<std::string, uint64_t> session_controllers_;
  std::unordered_map<std::string, uint64_t> blocked_controllers_;
};

// Detaches and destroys a Wayland portal MouseController whose shared portal
// session has stopped without calling RemoteInputDispatcher::WaitIdle(), which
// would deadlock if a controller is blocked with queued input while release
// retries fail against the dead portal.
//
// Returns true if no controller was active or a Wayland portal controller was
// torn down; returns false if the active controller does not use Wayland.
template <typename ReleaseButtons>
bool ResetDeadWaylandMouseController(std::mutex& mouse_controller_mutex,
                                     MouseController*& mouse_controller,
                                     NativeTouchSession& touch,
                                     ReleaseButtons&& release_all_buttons,
                                     RemoteInputDispatcher& remote_input) {
  MouseController* dead_controller = nullptr;
  {
    std::lock_guard<std::mutex> lock(mouse_controller_mutex);
    if (!mouse_controller) {
      touch = {};
    } else if (!mouse_controller->UsesWaylandPointer()) {
      return false;
    } else {
      dead_controller = mouse_controller;
      mouse_controller = nullptr;
      touch = {};
    }
  }

  // Clear button ownership only after detaching mouse_controller_ so
  // ReleaseRemoteMouseButtons sees the dead pointer controller is gone and
  // does not hold mouse_controller_mutex_ across remote_mouse_buttons_.mutex_.
  release_all_buttons();

  if (dead_controller) {
    dead_controller->Destroy();
    delete dead_controller;
  }

  remote_input.RetryPendingReleasesNow();
  return true;
}

}  // namespace crossdesk

#endif
