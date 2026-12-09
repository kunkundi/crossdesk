/* Copyright (c) 2026 by DI JUNKUN, All Rights Reserved. */
#ifndef _PRIVACY_WATCHDOG_H_
#define _PRIVACY_WATCHDOG_H_

#include <chrono>

namespace crossdesk {

// A window check counts as late this long after the AppKit thread finished
// the previous one.
constexpr auto kPrivacyCheckLatency = std::chrono::seconds(1);
// Longest privacy may rest on WindowServer's own view of the covers. The
// AppKit check also verifies the session and the hidden cursor, so a thread
// that stays late still ends privacy.
constexpr auto kPrivacyCheckStall = std::chrono::seconds(10);

// Whether the controller must give up privacy because the AppKit thread has
// not finished a window check for `since_check`. That thread runs each check
// behind whatever else it is doing, and the covers stay on screen without it,
// so latency alone is not a fault. A late check is tolerated only while
// `covers_protect` confirms that every display is still covered. The probe is
// not consulted for an on-time check.
template <typename Probe>
bool PrivacyChecksStopped(std::chrono::steady_clock::duration since_check,
                          Probe&& covers_protect) {
  return since_check > kPrivacyCheckLatency &&
         (since_check > kPrivacyCheckStall || !covers_protect());
}

}  // namespace crossdesk

#endif
