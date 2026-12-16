/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_RESOLUTION_STATE_H_
#define _DISPLAY_RESOLUTION_STATE_H_

#include <array>
#include <cstddef>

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
  // Keep a settled target until the user or the controller changes it. Another
  // controller may intentionally select a different mode in the meantime.
  struct FollowTarget {
    DisplayResolutionChange change;
    DisplayResolution original;
    std::size_t retries = 0;
    std::optional<uint64_t> retry_at = std::nullopt;
  };
  std::optional<FollowTarget> follow;

  bool ShowFailure() const {
    return failed && !(follow && follow->retry_at);
  }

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
      if (follow) follow->retry_at.reset();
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
    if (follow && follow->change.display_id == display.display_id &&
        follow->change.display_key == display.display_key &&
        follow->change.resolution == *closest) {
      if (!follow->retry_at || now < *follow->retry_at) return false;
      // Do not overwrite an intervening change made by the host or another controller.
      if (!(display.current == follow->original)) {
        follow->retry_at.reset();
        return false;
      }
    } else {
      follow = FollowTarget{change, display.current};
      failed = false;
    }
    if (!Begin(change, now)) return false;
    automatic_request = true;
    return true;
  }

  void RetryableFailure(uint32_t request_id, uint64_t now) {
    if (!pending || requested.request_id != request_id) return;
    pending = false;
    failed = true;
    static constexpr std::array<uint64_t, 3> delays_ms{1000, 2000, 5000};
    if (automatic_request && follow && follow->retries < delays_ms.size())
      follow->retry_at = now + delays_ms[follow->retries++];
  }

  const DisplayResolutionInfo *RequestedDisplay(
      const std::vector<DisplayResolutionInfo> &list) const {
    for (const auto &display : list)
      if (display.display_id == requested.display_id && display.display_key == requested.display_key)
        return &display;
    return nullptr;
  }

  void UpdateDisplays(std::vector<DisplayResolutionInfo> actual) {
    if (automatic_request && follow && (pending || failed)) {
      const auto *reported = RequestedDisplay(actual);
      if (reported && reported->current == requested.resolution) {
        // A host announcement can confirm the switch even if the reply was lost.
        pending = false;
        failed = false;
        follow->retry_at.reset();
      } else if (reported && failed && !follow->retry_at) {
        // After a rejection or exhausted retries, wait for new capabilities.
        const auto *previous = RequestedDisplay(displays);
        if (!previous || previous->modes != reported->modes) follow.reset();
      }
    }
    displays = std::move(actual);
  }

  std::optional<DisplayResolutionPreference> Complete(
      const DisplayResolutionChange &response, std::vector<DisplayResolutionInfo> actual,
      uint64_t now) {
    if ((!pending && !failed) || response.request_id != requested.request_id ||
        response.display_id != requested.display_id ||
        response.display_key != requested.display_key ||
        !(response.resolution == requested.resolution))
      return std::nullopt;
    displays = std::move(actual);
    const auto *display = RequestedDisplay(displays);
    const bool matched = display && display->current == requested.resolution;
    if (automatic_request && response.accepted && !matched) {
      // A mode change can still be propagating when the host takes its snapshot.
      // A late snapshot must leave the retry scheduled by Expire intact.
      RetryableFailure(response.request_id, now);
      return std::nullopt;
    }
    pending = false;
    if (follow) follow->retry_at.reset();
    failed = !matched || (!automatic_request && !response.accepted);
    // Only explicit fixed choices belong in the startup preferences.
    if (failed || automatic_request) return std::nullopt;
    return display->CurrentPreference();
  }

  void Expire(uint64_t now) {
    if (pending && now - request_tick >= 10000)
      RetryableFailure(requested.request_id, now);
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
