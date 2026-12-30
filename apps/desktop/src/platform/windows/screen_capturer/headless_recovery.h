/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-23
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _HEADLESS_RECOVERY_H_
#define _HEADLESS_RECOVERY_H_

#include <atomic>
#include <cstdint>
#include <string_view>

namespace crossdesk {

// Debounce topology probes on the management thread. Only the result of
// provisioning is shared with the worker. A transient desktop switch or
// notifications from our own failed adapter must not restart the retry loop.
class HeadlessRecovery {
 public:
  void Reset() {
    suspected_ = false;
    attempted_ = false;
    Succeeded();
  }

  void Succeeded() { failures_ = 0; }
  bool HasFailure() const { return failures_ != 0; }

  bool RetryAllowed(uint64_t now) const {
    return failures_ < kMaxFailures &&
           (!attempted_ || now - last_attempt_ >= 15000);
  }

  // Return true when automatic attempts must stop. A timed-out PnPUtil
  // can still be running and a rejected elevation needs user intervention.
  bool RecordFailure(std::string_view error) {
    if (error == "cancelled") return false;
    const auto operation = error.substr(0, error.find(':'));
    if (operation == "vdd_device_add_failed" || operation == "vdd_driver_conflict" ||
        operation == "vdd_stage_failed" || operation == "vdd_package_not_staged" ||
        operation == "vdd_delete_driver_failed" || operation == "vdd_remove_device_failed" ||
        operation == "vdd_restart_required" || operation == "vdd_package_missing" ||
        operation == "vdd_unsupported_architecture" || operation == "vdd_elevation_failed" ||
        operation == "vdd_elevation_declined") {
      failures_ = kMaxFailures;
      return true;
    }
    return ++failures_ >= kMaxFailures;
  }

  bool ShouldProvision(uint64_t now, bool headless, bool busy, bool active) {
    if (!headless) {
      suspected_ = false;
      return false;
    }
    if (!suspected_) {
      suspected_ = true;
      since_ = now;
    }
    return !busy && !active && now - since_ >= 1000 && RetryAllowed(now);
  }

  void Attempted(uint64_t now) {
    attempted_ = true;
    last_attempt_ = now;
  }

 private:
  static constexpr unsigned kMaxFailures = 3;
  std::atomic<unsigned> failures_{0};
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
