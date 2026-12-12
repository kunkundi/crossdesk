/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_RESOLUTION_STATE_H_
#define _DISPLAY_RESOLUTION_STATE_H_

#include <algorithm>

#include <display_resolution.h>

namespace crossdesk {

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

  std::optional<DisplayResolutionPreference> Complete(const DisplayResolutionChange &response,
                std::vector<DisplayResolutionInfo> actual) {
    if (response.request_id != requested.request_id ||
        response.display_id != requested.display_id ||
        response.display_key != requested.display_key ||
        !(response.resolution == requested.resolution))
      return std::nullopt;
    displays = std::move(actual);
    pending = false;
    failed = !response.accepted;
    if (response.accepted) {
      const auto found = std::find_if(
          displays.begin(), displays.end(), [&](const auto &display) {
            return display.display_id == response.display_id &&
                   display.display_key == response.display_key &&
                   display.current == response.resolution;
          });
      if (found != displays.end()) return found->CurrentPreference();
      failed = true;
    }
    return std::nullopt;
  }

  void Expire(uint64_t now) {
    if (pending && now - request_tick >= 10000) {
      pending = false;
      failed = true;
    }
  }
};

// Initial host information can arrive before Connected. Consume it only once
// per connection, and let legacy controllers without metadata start after a
// bounded wait. Late metadata can still apply the remembered selection.
struct DisplayResolutionStartup {
  bool connected = false;
  bool received = false;
  bool applied = false;
  bool deferred = false;
  uint64_t deadline = 0;
  uint64_t retry_deadline = 0;
  std::vector<DisplayResolutionPreference> preferences;

  void Begin(uint64_t now) {
    if (connected) return;
    connected = true;
    deadline = now + 2000;
  }

  void Receive(std::vector<DisplayResolutionPreference> values) {
    if (received) return;
    preferences = std::move(values);
    received = true;
  }

  void Defer() {
    if (connected && received && !applied) {
      deferred = true;
      retry_deadline = 0;
    }
  }

  bool DeferUntilDisplaysReady(uint64_t now, uint64_t grace_ms = 5000) {
    if (!connected || !received || applied) return false;
    deferred = true;
    if (retry_deadline == 0) retry_deadline = now + grace_ms;
    return now < retry_deadline;
  }

  void MarkApplied() {
    applied = true;
    deferred = false;
    retry_deadline = 0;
    preferences.clear();
  }

  void CancelDisplay(const std::string &display_key) {
    preferences.erase(
        std::remove_if(preferences.begin(), preferences.end(),
                       [&](const DisplayResolutionPreference &preference) {
                         return preference.display_key == display_key;
                       }),
        preferences.end());
    if (received && !applied && preferences.empty()) {
      MarkApplied();
    }
  }

  bool NeedsApply(bool user_desktop_active = true) const {
    if (!connected || !received || applied) return false;
    return user_desktop_active || !deferred;
  }

  bool Ready(uint64_t now, bool user_desktop_active = true) const {
    return !connected || applied || deferred || !user_desktop_active ||
           (!received && now >= deadline);
  }
};

} // namespace crossdesk

#endif
