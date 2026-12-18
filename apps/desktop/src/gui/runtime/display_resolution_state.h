/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_RESOLUTION_STATE_H_
#define _DISPLAY_RESOLUTION_STATE_H_

#include <display_resolution.h>

namespace crossdesk {

inline const DisplayResolutionInfo *FindResolutionDisplay(
    const std::vector<DisplayResolutionInfo> &displays,
    const DisplayResolutionChange &change) {
  for (const auto &display : displays)
    if (display.display_id == change.display_id && display.display_key == change.display_key)
      return &display;
  return nullptr;
}

// Guarded by RemoteSession::display_resolution_mutex_. The current selection
// always comes from the host, never from an unacknowledged request.
struct DisplayResolutionState {
  std::vector<DisplayResolutionInfo> displays;
  DisplayResolutionChange requested;
  bool pending = false;
  bool failed = false;
  uint64_t request_tick = 0;

  bool Begin(const DisplayResolutionChange &selection, uint64_t now) {
    if (pending)
      return false;
    for (const auto &display : displays) {
      if (!SupportsDisplayResolution(display, selection))
        continue;
      if (display.current == selection.resolution)
        return false;
      uint32_t next = requested.request_id + 1;
      if (next == 0)
        next = 1;
      requested = {display.display_id, display.display_key,
                   selection.resolution, next, false};
      pending = true;
      failed = false;
      request_tick = now;
      return true;
    }
    return false;
  }

  // Older hosts can accept a change before the driver reports the new mode.
  // Only an explicit acceptance allows a later host snapshot to confirm it.
  std::optional<DisplayResolutionPreference> UpdateDisplays(
      std::vector<DisplayResolutionInfo> actual) {
    displays = std::move(actual);
    if (!pending || !requested.accepted) return std::nullopt;
    const auto *display = FindResolutionDisplay(displays, requested);
    if (!display || !(display->current == requested.resolution)) return std::nullopt;
    pending = false;
    failed = false;
    return display->CurrentPreference();
  }

  bool Matches(const DisplayResolutionChange &response) const {
    return pending && response.request_id == requested.request_id &&
           response.display_id == requested.display_id &&
           response.display_key == requested.display_key &&
           response.resolution == requested.resolution;
  }

  std::optional<DisplayResolutionPreference> Complete(const DisplayResolutionChange &response,
                std::vector<DisplayResolutionInfo> actual) {
    if (!Matches(response)) return std::nullopt;
    requested.accepted = response.accepted;
    pending = response.accepted;
    failed = !response.accepted;
    return UpdateDisplays(std::move(actual));
  }

  bool Expire(uint64_t now) {
    if (pending && now - request_tick >= 10000) {
      pending = false;
      failed = true;
      return true;
    }
    return false;
  }
};

// Initial host information can arrive before Connected. Give the remembered
// modes a head start, then let capture run while pending modes are retried.
struct DisplayResolutionStartup {
  bool connected = false;
  bool received = false;
  uint64_t capture_deadline = 0;
  uint64_t next_attempt = 0;
  uint64_t retry_deadline = 0;
  std::vector<DisplayResolutionPreference> preferences;

  void Begin(uint64_t now) {
    if (connected) return;
    connected = true;
    capture_deadline = now + 2000;
  }

  void Receive(std::vector<DisplayResolutionPreference> values) {
    if (received) return;
    preferences = std::move(values);
    received = true;
  }

  bool NeedsApply(uint64_t now) const {
    return connected && !preferences.empty() && now >= next_attempt;
  }

  void RetryPending(std::vector<DisplayResolutionPreference> remaining,
                    uint64_t now) {
    if (retry_deadline == 0) retry_deadline = now + 5000;
    if (now >= retry_deadline) remaining.clear();
    preferences = std::move(remaining);
    next_attempt = std::min(now + 250, retry_deadline);
  }

  bool Ready(uint64_t now) const {
    return !connected || (received && preferences.empty()) || now >= capture_deadline;
  }
};

} // namespace crossdesk

#endif
