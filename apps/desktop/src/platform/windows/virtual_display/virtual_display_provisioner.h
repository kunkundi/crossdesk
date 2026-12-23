/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef CROSSDESK_VIRTUAL_DISPLAY_PROVISIONER_H_
#define CROSSDESK_VIRTUAL_DISPLAY_PROVISIONER_H_

#include <Windows.h>

#include <atomic>
#include <string>

#include "vdd_display.h"

namespace crossdesk {

// Session-scoped VDD virtual display for a host without any monitor.
// Elevated hosts create the software device locally. Other hosts keep a
// lease on the device owner until they finish or their process exits.
// Release() unplugs only what this object plugged.
class VirtualDisplayProvisioner {
 public:
  VirtualDisplayProvisioner() = default;
  ~VirtualDisplayProvisioner() { Release(); }
  VirtualDisplayProvisioner(const VirtualDisplayProvisioner&) = delete;
  VirtualDisplayProvisioner& operator=(const VirtualDisplayProvisioner&) =
      delete;

  bool Acquire(VirtualDisplaySettings settings, std::string* error, bool for_privacy = false);
  // Owner calls this before launching an Acquire worker. Clearing cancellation
  // inside the worker would lose a Stop() racing with thread startup.
  void PrepareAcquire() { cancel_.store(false, std::memory_order_relaxed); }
  void Release();
  bool active() const { return active_.load(std::memory_order_relaxed); }
  // True when Release() has something to undo. Read on the owner's thread
  // after the provisioning worker has been joined.
  bool NeedsRelease() const {
    return active() || display_.owned();
  }
  // Makes a blocking Acquire() return early with "cancelled" at its next poll
  // (helper install/plug can take up to two minutes).
  void RequestCancel() { cancel_.store(true, std::memory_order_relaxed); }

 private:
  bool Cancelled() const { return cancel_.load(std::memory_order_relaxed); }

  // Acquire/Release run on the owner's provisioning worker; active() and
  // RequestCancel() are used from other threads.
  std::atomic<bool> active_{false};
  std::atomic<bool> cancel_{false};
  std::wstring bound_source_;
  VddDisplay display_;
  VddScaleOverride scale_;
};

}  // namespace crossdesk

#endif  // CROSSDESK_VIRTUAL_DISPLAY_PROVISIONER_H_
