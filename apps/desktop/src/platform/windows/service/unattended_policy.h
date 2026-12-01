#pragma once

#include <cstdint>

namespace crossdesk {
// Count completed monitor intervals, excluding time spent suspended.
class UnattendedHeartbeat {
 public:
  bool Expired(bool progressed, uint32_t interval_ms) {
    if (progressed) remaining_ms_ = 30000;
    else if (remaining_ms_ <= interval_ms) return true;
    else remaining_ms_ -= interval_ms;
    return false;
  }

 private:
  uint32_t remaining_ms_ = 120000;  // Allow for initial capture/device setup.
};

enum class UnattendedProcessAction { keep, start, stop };

// No logged-in-user condition: a console at the sign-in screen is a valid
// target. Lock/unlock and GUI presence must not interrupt an existing host.
inline UnattendedProcessAction UnattendedAction(bool enabled,
                                                uint32_t console_session,
                                                bool running,
                                                uint32_t process_session) {
  constexpr uint32_t unavailable = 0xFFFFFFFFu;
  const bool target =
      enabled && console_session != unavailable && console_session != 0;
  if (running)
    return target && process_session == console_session
               ? UnattendedProcessAction::keep
               : UnattendedProcessAction::stop;
  return target ? UnattendedProcessAction::start
                : UnattendedProcessAction::keep;
}
}  // namespace crossdesk
