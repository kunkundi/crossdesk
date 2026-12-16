/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_RESOLUTION_STATE_H_
#define _DISPLAY_RESOLUTION_STATE_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>
#include <map>

#include <display_resolution.h>

namespace crossdesk {

// Guarded by RemoteSession::display_resolution_mutex_. The current selection
// always comes from the host, never from an unacknowledged request.
struct DisplayResolutionState {
  struct FollowTarget {
    DisplayResolution mode;
    DisplayResolution original;
    std::size_t retries = 0;
    std::optional<uint64_t> retry_at;
  };

  struct Display {
    DisplayResolutionInfo info;
    uint64_t last_seen = 0;
    std::optional<bool> follow_enabled;
    bool save_failed = false;
    DisplayResolutionChange requested;
    bool pending = false;
    bool failed = false;
    bool automatic = false;
    uint64_t request_tick = 0;
    std::optional<FollowTarget> follow;

    bool ShowFailure() const { return failed && !(follow && follow->retry_at); }

    void SetPreference(bool enabled, bool saved) {
      // The user's choice is effective in this session even if the disk is full.
      follow_enabled = enabled;
      save_failed = !saved;
      requested = {};
      pending = failed = automatic = false;
      follow.reset();
    }

    void RetryableFailure(uint64_t now) {
      if (!pending) return;
      pending = false;
      failed = true;
      static constexpr std::array<uint64_t, 3> delays_ms{1000, 2000, 5000};
      if (automatic && follow && follow->retries < delays_ms.size())
        follow->retry_at = now + delays_ms[follow->retries++];
    }

    void Expire(uint64_t now) {
      if (pending && now - request_tick >= 10000) RetryableFailure(now);
    }

    void Update(DisplayResolutionInfo actual, uint64_t now) {
      if (info.display_id != actual.display_id && requested.request_id != 0) {
        // A hotplug can move this display to a new slot. Retire the old
        // request without giving this target a fresh retry budget.
        RetryableFailure(now);
        requested = {};
      }
      if (automatic && follow && (pending || failed)) {
        if (actual.current == follow->mode || !(actual.current == follow->original)) {
          // A host announcement confirms the target or supersedes it with a
          // different controller's choice. A late reply must not undo either.
          pending = failed = false;
          follow->retry_at.reset();
        } else if (ShowFailure() && info.modes != actual.modes &&
                   !std::is_permutation(info.modes.begin(), info.modes.end(),
                                        actual.modes.begin(), actual.modes.end())) {
          follow.reset();
          failed = false;
        }
      }
      info = std::move(actual);
    }
  };

  Display *Find(int id) {
    for (auto &[_, display] : displays)
      if (display.last_seen == generation && display.info.display_id == id) return &display;
    return nullptr;
  }

  void UpdateDisplays(std::vector<DisplayResolutionInfo> actual, uint64_t now) {
    ++generation;
    for (auto &info : actual) {
      if (info.modes.empty()) continue;
      auto &display = displays[info.display_key];
      display.last_seen = generation;
      display.Update(std::move(info), now);
    }
    // Retain a previous topology through transient empty announcements, but
    // bound the number of retired identities kept across repeated hotplug.
    while (displays.size() > 2 * kMaxResolutionDisplays) {
      const auto oldest = std::min_element(displays.begin(), displays.end(),
          [](const auto &a, const auto &b) { return a.second.last_seen < b.second.last_seen; });
      displays.erase(oldest);
    }
  }

  void SetDesktopAvailable(bool available) {
    if (desktop_available == available) return;
    desktop_available = available;
    if (!available) return;
    for (auto &[_, display] : displays) {
      // A Windows host can reject a switch while locked without changing
      // its supported modes. Re-arm only interrupted automatic requests.
      if (display.automatic && (display.pending || display.failed)) {
        display.pending = display.failed = false;
        display.follow.reset();
      }
    }
  }

  bool Begin(Display &display, DisplayResolution mode, uint64_t now, bool automatic = false) {
    const auto &info = display.info;
    if (!desktop_available || display.pending || display.last_seen != generation ||
        info.current == mode ||
        std::find(info.modes.begin(), info.modes.end(), mode) == info.modes.end())
      return false;
    if (++next_request_id == 0) ++next_request_id;
    display.requested = {info.display_id, info.display_key, mode, next_request_id, false};
    if (display.follow) display.follow->retry_at.reset();
    display.automatic = automatic;
    display.pending = true;
    display.failed = false;
    display.request_tick = now;
    return true;
  }

  static DisplayResolution MatchControllerMode(const DisplayResolutionInfo &display,
                                               DisplayResolution target) {
    if (!ValidDisplayResolution(target)) return {};
    DisplayResolution best{};
    double best_cost = std::numeric_limits<double>::infinity();
    std::optional<double> current_cost;
    for (const auto &mode : display.modes) {
      if (mode == target) return mode;
      if (!ValidDisplayResolution(mode)) continue;

      const double x = double(mode.width) / target.width;
      const double y = double(mode.height) / target.height;
      // After aspect-fit scaling, the longer relative axis fills the screen.
      // The other fills min(x, y) / max(x, y) of its available length.
      const double unused_area = 1.0 - std::min(x, y) / std::max(x, y);
      const double cost = unused_area + (x - 1) * (x - 1) + (y - 1) * (y - 1);
      if (mode == display.current) current_cost = cost;
      if (cost < best_cost) {
        best = mode;
        best_cost = cost;
      }
    }
    // Keep the active mode if its cost is within 1% of the best supported mode.
    if (current_cost && *current_cost <= best_cost * 1.01) return display.current;
    return best;
  }

  bool BeginFollowing(Display &display, DisplayResolution target, uint64_t now) {
    if (!desktop_available || display.pending || !display.follow_enabled.value_or(false))
      return false;
    const auto closest = MatchControllerMode(display.info, target);
    if (!ValidDisplayResolution(closest)) return false;
    auto &follow = display.follow;
    if (follow && follow->mode == closest) {
      if (!follow->retry_at || now < *follow->retry_at) return false;
      if (!(display.info.current == follow->original)) {
        follow->retry_at.reset();
        return false;
      }
    } else {
      follow = FollowTarget{closest, display.info.current, 0, std::nullopt};
      display.failed = false;
    }
    return Begin(display, closest, now, true);
  }

  Display *RequestedDisplay(const DisplayResolutionChange &change) {
    const auto it = displays.find(change.display_key);
    if (it == displays.end()) return nullptr;
    auto &display = it->second;
    const auto &request = display.requested;
    if ((!display.pending && !display.failed) || !request.request_id ||
        request.request_id != change.request_id ||
        request.display_id != change.display_id || !(request.resolution == change.resolution))
      return nullptr;
    return &display;
  }

  Display *Complete(
      const DisplayResolutionChange &response, std::vector<DisplayResolutionInfo> actual,
      uint64_t now) {
    auto *display = RequestedDisplay(response);
    if (!display) return nullptr;
    // Replies include every display. Only the requested display belongs to
    // this transaction. Topology and other displays come from host info.
    const auto found = std::find_if(actual.begin(), actual.end(), [&](const auto &item) {
      return item.display_id == response.display_id && item.display_key == response.display_key;
    });
    const bool matched = found != actual.end() && found->current == response.resolution;
    if (found != actual.end() && (display->pending || matched)) {
      if (found->modes.empty()) found->modes = std::move(display->info.modes);
      display->info = std::move(*found);
    }
    if (display->automatic && response.accepted && !matched) {
      display->RetryableFailure(now);
      return nullptr;
    }
    display->pending = false;
    if (display->follow) display->follow->retry_at.reset();
    display->failed = !matched || (!display->automatic && !response.accepted);
    // Only confirmed manual choices are persisted as fixed startup modes.
    return display->failed || display->automatic ? nullptr : display;
  }

  bool desktop_available = true;

private:
  std::map<std::string, Display> displays;
  uint64_t generation = 0;
  uint32_t next_request_id = 0;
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
