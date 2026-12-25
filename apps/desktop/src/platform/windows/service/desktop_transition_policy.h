/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-08
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DESKTOP_TRANSITION_POLICY_H_
#define _DESKTOP_TRANSITION_POLICY_H_

#include <cstdint>
#include <string>

namespace crossdesk {

inline bool PreferUserDesktopInput(bool user_desktop_active,
                                   bool consent_ui_visible) {
  // Windows can display an elevated UAC dialog on Default when secure-desktop
  // prompting is disabled. Preserve its authorized SYSTEM input path.
  return user_desktop_active && !consent_ui_visible;
}

inline bool PreferUserDesktopInput(bool user_desktop_active,
                                   bool consent_ui_visible,
                                   bool service_available,
                                   bool process_elevated) {
  // If the recipient's integrity is unknown, preserve the existing default
  // for unelevated hosts. A first click may target an elevated background app.
  return PreferUserDesktopInput(user_desktop_active, consent_ui_visible) &&
         (process_elevated || !service_available);
}

inline bool IsDesktopInputSetupPending(const std::string& error) {
  // These failures explicitly precede injection; timeouts remain ambiguous.
  return error == "interactive_state_pending" ||
         error == "secure_input_helper_not_ready" ||
         error == "secure_input_not_active";
}

inline bool IsCurrentDesktopSample(uint64_t sample_started, uint64_t event_tick,
                                   bool lock_known, bool session_locked,
                                   bool sample_locked) {
  // A reply received after a notification can still contain a pre-event sample.
  return (event_tick == 0 || sample_started > event_tick) &&
         (!lock_known || session_locked == sample_locked);
}

// A retry is allowed only when the first path rejected the input before
// injection. In particular, a failed pipe read or write is ambiguous.
enum class DesktopInputRetry { none, on_change, service, local, service_unreachable };

struct DesktopInputResult {
  bool delivered = false;
  DesktopInputRetry retry = DesktopInputRetry::none;

  static DesktopInputResult ServiceFailure(const std::string& error) {
    if (error == "pipe_unavailable" || error == "pipe_connect_failed")
      return {false, DesktopInputRetry::service_unreachable};
    if (IsDesktopInputSetupPending(error))
      return {false, DesktopInputRetry::on_change};
    return {};
  }
};

template <typename ProbeRoute, typename SendUser, typename SendSecure>
bool DispatchDesktopInput(ProbeRoute probe, SendUser send_user,
                          SendSecure send_secure) {
  const auto route = probe();
  bool local = route.UseLocal();
  auto result = local ? send_user() : send_secure();
  if (!result.delivered) {
    using Retry = DesktopInputRetry;
    bool retry = (local && result.retry == Retry::service) ||
                 (!local && result.retry == Retry::local);
    if (result.retry == Retry::on_change) {
      retry = probe().UseLocal() != local;
    } else if (!local && result.retry == Retry::service_unreachable &&
               route.AllowsLocalFallback()) {
      // A portable install may have no service. Recheck the desktop and
      // recipients after startup failed before allowing local injection.
      retry = probe().AllowsLocalFallback();
    }
    // At most one synchronous retry, never a second attempt on the same path.
    if (retry) {
      local = !local;
      result = local ? send_user() : send_secure();
    }
  }
  route.LogResult(local, result.delivered);
  return result.delivered;
}

}  // namespace crossdesk
#endif  // _DESKTOP_TRANSITION_POLICY_H_
