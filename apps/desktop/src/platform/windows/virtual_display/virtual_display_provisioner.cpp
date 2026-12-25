/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "virtual_display_provisioner.h"

#include "rd_log.h"

namespace crossdesk {

bool VirtualDisplayProvisioner::Acquire(VirtualDisplaySettings settings,
                                        std::string* error, bool for_privacy) {
  const auto mode = settings.mode;
  std::string local_error;
  if (error == nullptr) error = &local_error;
  if (Cancelled()) {
    *error = "cancelled";
    return false;
  }
  if (active() && !for_privacy) {
    const auto source = FindVddDisplayDeviceName();
    if (!source.empty()) {
      // The startup handshake may already have applied this controller's
      // saved size to a persistent headless display before capture starts.
      const bool rebound = source != bound_source_;
      std::string mode_error;
      const bool adjusted = rebound ? ApplyVddDisplayMode(mode, &mode_error)
                                    : SyncVddRefreshRate(false, &mode_error);
      // A refused timing must not clear the capture binding on reconnect.
      // The management thread can retry when the desktop is accessible.
      if (!adjusted) {
        if (FindVddDisplayDeviceName() != source) {
          *error = "vdd_monitor_not_attached";
          return false;
        }
        LOG_WARN("VDD: keeping the active mode, error={}", mode_error);
      }
      // The first scale query can fail on the lock screen. Retry even when
      // DISPLAYn is unchanged. Apply leaves an existing override alone.
      if (!Cancelled()) scale_.Apply(settings.scale_percent);
      bound_source_ = source;
      return true;
    }
  }

  scale_.Restore();
  active_.store(false, std::memory_order_relaxed);
  const ULONGLONG started = GetTickCount64();
  if (!display_.Acquire(settings, for_privacy, error, cancel_)) {
    LOG_WARN("VDD: provisioning failed after {} ms, error={}", GetTickCount64() - started, *error);
    return false;
  }
  if (Cancelled()) {
    *error = "cancelled";
    Release();
    return false;
  }
  // Display configuration must run on the caller's interactive desktop.
  if (!for_privacy) {
    bound_source_ = FindVddDisplayDeviceName();
    std::string mode_error;
    if (!ApplyVddDisplayMode(mode, &mode_error))
      LOG_WARN("VDD: keeping the driver default mode, error={}", mode_error);
    if (!Cancelled()) scale_.Apply(settings.scale_percent);
  }
  active_.store(true, std::memory_order_relaxed);
  LOG_INFO("VDD: {} monitor ready in {} ms (requested {}x{})",
           settings.extended_output ? "extension" : for_privacy ? "privacy" : "headless",
           GetTickCount64() - started, mode.width, mode.height);
  return true;
}

void VirtualDisplayProvisioner::Release() {
  bound_source_.clear();
  scale_.Restore();
  active_.store(false, std::memory_order_relaxed);
  if (!display_.owned()) return;
  std::string error;
  if (!display_.Release(&error)) LOG_WARN("VDD: release failed, error={}", error);
  else LOG_INFO("VDD: monitor released");
}

}  // namespace crossdesk
