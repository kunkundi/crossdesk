/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-23
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _HEADLESS_RECOVERY_H_
#define _HEADLESS_RECOVERY_H_

#include <cstdint>

namespace crossdesk {

// Management-thread policy. Debounce mode changes and bound retries after a
// failed install. Capture progress is intentionally separate from DXGI retries.
class HeadlessRecovery {
 public:
  void Reset() { *this = {}; }

  bool ShouldProvision(uint64_t now, bool headless, bool busy, bool active) {
    if (!headless) {
      suspected_ = false;
      return false;
    }
    if (!suspected_) {
      suspected_ = true;
      since_ = now;
    }
    return !busy && !active && now - since_ >= 1000 &&
           (!attempted_ || now - last_attempt_ >= 15000);
  }

  void Attempted(uint64_t now) {
    attempted_ = true;
    last_attempt_ = now;
  }

 private:
  bool suspected_ = false;
  bool attempted_ = false;
  uint64_t since_ = 0;
  uint64_t last_attempt_ = 0;
};

// A display can disappear while DXGI is still active and return after GDI
// takes over. Keep the retry armed across backend and topology transitions.
class DisplayReturnRecovery {
 public:
  void Reset() { *this = {}; }

  void DisplayLost() {
    pending_ = true;
    gpu_since_ = 0;
  }

  void BackendChanged() { gpu_since_ = 0; }

  void Attempted(uint64_t now) {
    last_attempt_ = now;
    pending_ = true;
  }

  bool ShouldRetry(uint64_t now, bool using_gdi, uint64_t last_delivery) {
    if (!pending_) return false;
    if (using_gdi) {
      return !last_attempt_ ||
             (now >= last_attempt_ && now - last_attempt_ >= kRetryIntervalMs);
    }
    // Start() can succeed before DXGI asynchronously requests cursor-free
    // capture. Require delivered GPU frames spanning a full retry interval.
    // A cached delivery from before the outage cannot count toward stability.
    if (!gpu_since_ && last_delivery) gpu_since_ = now;
    if (gpu_since_ && last_delivery >= gpu_since_ &&
        last_delivery - gpu_since_ >= kRetryIntervalMs)
      pending_ = false;
    return false;
  }

 private:
  static constexpr uint64_t kRetryIntervalMs = 15000;
  bool pending_ = false;
  uint64_t last_attempt_ = 0;
  uint64_t gpu_since_ = 0;
};

}  // namespace crossdesk

#endif
