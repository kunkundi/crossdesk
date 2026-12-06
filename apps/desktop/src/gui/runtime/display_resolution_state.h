/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_RESOLUTION_STATE_H_
#define _DISPLAY_RESOLUTION_STATE_H_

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
  bool automatic_request = false;
  // One attempt per local mode/remote display. A second controller may
  // intentionally choose a different mode after our request completes.
  std::optional<DisplayResolutionChange> last_follow_target;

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
      automatic_request = false;
      pending = true;
      failed = false;
      request_tick = now;
      return true;
    }
    return false;
  }

  bool BeginFollowing(const DisplayResolutionInfo &display, DisplayResolution target, uint64_t now) {
    if (pending || !ValidDisplayResolution(target) || display.modes.empty()) return false;
    const auto distance = [&](DisplayResolution mode) {
      const int64_t dx = int64_t(mode.width) - target.width;
      const int64_t dy = int64_t(mode.height) - target.height;
      return dx * dx + dy * dy;
    };
    const auto closest = std::min_element(display.modes.begin(), display.modes.end(),
        [&](const auto &a, const auto &b) {
          const auto da = distance(a), db = distance(b);
          return da == db ? a == display.current && !(b == display.current) : da < db;
        });
    const DisplayResolutionChange change{display.display_id, display.display_key, *closest};
    if (last_follow_target && last_follow_target->display_id == display.display_id &&
        last_follow_target->display_key == display.display_key &&
        last_follow_target->resolution == *closest) return false;
    last_follow_target = change;
    failed = false;
    if (!Begin(change, now)) return false;
    automatic_request = true;
    return true;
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
      if (found != displays.end()) {
        // Only explicit fixed choices belong in the startup preferences.
        if (automatic_request) return std::nullopt;
        return found->CurrentPreference();
      }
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
  uint64_t deadline = 0;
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

  bool NeedsApply() const { return connected && received && !applied; }

  bool Ready(uint64_t now) const {
    return !connected || applied || (!received && now >= deadline);
  }
};

} // namespace crossdesk

#endif
