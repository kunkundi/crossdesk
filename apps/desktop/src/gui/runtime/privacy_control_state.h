/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-12
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PRIVACY_CONTROL_STATE_H_
#define _PRIVACY_CONTROL_STATE_H_

#include <cstdint>
#include <optional>

#include "remote_action.h"

namespace crossdesk {

inline constexpr uint64_t kPrivacyCommandTimeoutMs = 15000;

struct PrivacyControlState {
  bool active = false;
  bool enabled = false;
  bool off = false;
  bool unsupported = false;
  bool can_toggle = false;
  bool can_lock = false;
  bool can_restore = false;
};

// Use the same host-confirmed state for presentation and command admission.
// Missing confirmation or a failure makes only this toolbar control unavailable.
inline PrivacyControlState GetPrivacyControlState(
    const PrivacyStatus& status, bool received, bool command_pending,
    uint64_t status_age_ms, uint64_t command_age_ms) {
  PrivacyControlState result;
  const bool timeout = command_pending && command_age_ms > kPrivacyCommandTimeoutMs;
  result.can_lock = received && status.supported && status_age_ms <= 5000 &&
                    (!command_pending || command_age_ms >= kPrivacyCommandTimeoutMs);
  result.unsupported = timeout ||
      (received && (status_age_ms > 5000 || !status.supported ||
                    status.state == PrivacyState::failed));
  if (result.unsupported) return result;

  result.active = status.overlay_active || status.remote_paused ||
                  status.state == PrivacyState::on ||
                  status.state == PrivacyState::starting ||
                  status.state == PrivacyState::stopping ||
                  status.state == PrivacyState::failed;
  // A command in flight only gates repeated clicks; it adds no display state.
  result.enabled = received &&
                   status.state == PrivacyState::on && status.overlay_active &&
                   !status.remote_paused;
  result.off = received &&
               status.state == PrivacyState::off && !result.active;
  result.can_toggle = !command_pending && (result.active || received);
  result.can_restore = result.off && result.can_toggle && status.input_block_supported;
  return result;
}

struct PrivacyRequest {
  bool pending = false;
  uint64_t tick = 0;
  uint32_t revision = 0;
  // Only a toolbar click can change the preference. Heartbeats, automatic
  // activation and local unlock events report the shared host state.
  std::optional<bool> preference;

  std::optional<bool> Confirm(const PrivacyStatus& status, uint64_t now) {
    if (!pending || static_cast<int32_t>(status.revision - revision) <= 0 ||
        status.state == PrivacyState::starting || status.state == PrivacyState::stopping)
      return {};
    pending = false;
    if (!preference || now - tick > kPrivacyCommandTimeoutMs) return {};
    const auto controls = GetPrivacyControlState(status, true, false, 0, 0);
    if (*preference ? controls.enabled : controls.off) return preference;
    return {};
  }
};

}  // namespace crossdesk

#endif
