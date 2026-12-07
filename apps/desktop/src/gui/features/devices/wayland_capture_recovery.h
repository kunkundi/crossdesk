/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WAYLAND_CAPTURE_RECOVERY_H_
#define _WAYLAND_CAPTURE_RECOVERY_H_

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>

#include "device_controller.h"
#include "features/input/remote_input_dispatcher.h"
#include "native_touch_session.h"

namespace crossdesk {

// Tracks Wayland portal recovery state against controller connection epochs
// (device thread writes; ShareEnded() is read lock-free by HostInfo builders).
//
// Recording session_epoch_ while capture is active ensures that when the
// Wayland worker exits:
// 1. A fast disconnect + reconnect before UpdateInteractions() polls the exit
//    already has newest_epoch > session_epoch_ and is not mistakenly blocked.
// 2. When multiple controllers share a session and one disconnects after the
//    portal stops, newest_epoch <= failed_epoch_ keeps remaining peers blocked
//    so no spurious consent prompt appears.
class WaylandShareRecoveryState {
 public:
  bool ShareEnded() const { return share_ended_.load(); }

  void OnCaptureStarted(uint64_t newest_epoch) {
    share_ended_.store(false);
    session_epoch_ = newest_epoch;
  }

  void OnCaptureActive(uint64_t newest_epoch) {
    session_epoch_ = std::max(session_epoch_, newest_epoch);
  }

  void OnWorkerExited() {
    share_ended_.store(true);
    failed_epoch_ = session_epoch_;
    session_epoch_ = 0;
  }

  void OnCaptureStopped() { session_epoch_ = 0; }

  bool AllowCaptureStart(uint64_t newest_epoch,
                         bool mouse_controller_started) const {
    return !ShareEnded() ||
           (newest_epoch > failed_epoch_ && !mouse_controller_started);
  }

  void Reset() {
    share_ended_.store(false);
    session_epoch_ = 0;
    failed_epoch_ = 0;
  }

 private:
  std::atomic<bool> share_ended_{false};
  uint64_t session_epoch_ = 0;
  uint64_t failed_epoch_ = 0;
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
