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
#include <utility>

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
  struct FollowTarget {
    DisplayResolution mode;
    DisplayResolution original;
    std::size_t retries = 0;
    std::optional<uint64_t> retry_at;
  };

  struct Display {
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

    bool Expire(uint64_t now) {
      if (!pending || now - request_tick < 10000) return false;
      RetryableFailure(now);
      return true;
    }

    void Update(const DisplayResolutionInfo &actual, const DisplayResolutionInfo *previous,
                bool moved, uint64_t now) {
      Expire(now);
      if (moved || (!previous && automatic && pending)) {
        // Retire in-flight automatic requests across a topology gap even
        // when the same native screen returns in its original slot.
        RetryableFailure(now);
        requested = {};
      }
      // Re-evaluate a settled target on reattachment, not on ordinary mode
      // changes by the host or another controller. Keep in-flight backoff.
      if ((!previous || moved) && !pending && follow) {
        if (follow->retry_at) {
          follow->original = actual.current;
        } else {
          follow.reset();
          failed = false;
        }
      }
      if (!automatic || !follow || (!pending && !failed)) return;
      if (actual.current == follow->mode || !(actual.current == follow->original)) {
        pending = failed = false;
        follow->retry_at.reset();
      } else if (ShowFailure() && previous && previous->modes != actual.modes &&
                 !std::is_permutation(previous->modes.begin(), previous->modes.end(),
                                      actual.modes.begin(), actual.modes.end())) {
        follow.reset();
        failed = false;
      }
    }
  };

  // X11 mirrors advertise several slots for one native display. Keep every
  // slot addressable but serialize requests and preferences by native key.
  const DisplayResolutionInfo *Find(int id) const {
    const auto it = slots.find(id);
    return it == slots.end() ? nullptr : &it->second;
  }

  Display &StateFor(const DisplayResolutionInfo &info) { return displays.at(info.display_key); }

  std::vector<DisplayResolutionPreference> UpdateDisplays(
      std::vector<DisplayResolutionInfo> actual, uint64_t now) {
    std::vector<DisplayResolutionPreference> confirmed;
    auto previous = std::exchange(slots, {});
    for (auto &info : actual)
      if (!info.modes.empty()) slots.emplace(info.display_id, std::move(info));

    ++generation;
    for (const auto &[_, info] : slots) {
      auto &display = displays[info.display_key];
      if (display.last_seen == generation) continue;
      display.last_seen = generation;
      const auto &request = display.requested;
      const auto *requested = Find(request.display_id);
      const bool matches = request.request_id && requested &&
                           requested->display_key == info.display_key;
      const auto &snapshot = matches ? *requested : info;
      const auto old = previous.find(snapshot.display_id);
      const auto *prior = old != previous.end() && old->second.display_key == info.display_key
                              ? &old->second : nullptr;
      display.Update(snapshot, prior, request.request_id && !matches, now);
      // An older host may acknowledge a manual request before its driver
      // publishes the new mode. An unsolicited snapshot alone is insufficient.
      if (matches && display.pending && !display.automatic && request.accepted &&
          snapshot.current == request.resolution) {
        display.pending = false;
        confirmed.push_back(snapshot.CurrentPreference());
      }
    }
    // Retain a previous topology through transient empty announcements, but
    // bound the number of retired identities kept across repeated hotplug.
    while (displays.size() > 2 * kMaxResolutionDisplays) {
      const auto oldest = std::min_element(displays.begin(), displays.end(),
          [](const auto &a, const auto &b) { return a.second.last_seen < b.second.last_seen; });
      displays.erase(oldest);
    }
    return confirmed;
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

  bool Begin(const DisplayResolutionInfo &info, DisplayResolution mode, uint64_t now,
             bool automatic = false) {
    if (!IsCurrent(info)) return false;
    auto &display = StateFor(info);
    if (!desktop_available || display.pending || info.current == mode ||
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
                                               DisplayResolution target,
                                               float controller_scale = 1.0f) {
    if (!ValidDisplayResolution(target)) return {};
    // Compare logical desktop sizes without rounding fractional DPI ratios.
    const double ratio = double(display.desktop_scale) / controller_scale;
    const double width = target.width * ratio;
    const double height = target.height * ratio;
    DisplayResolution best{};
    double best_cost = std::numeric_limits<double>::infinity();
    std::optional<double> current_cost;
    for (const auto &mode : display.modes) {
      if (!ValidDisplayResolution(mode)) continue;

      const double x = mode.width / width;
      const double y = mode.height / height;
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

  bool BeginFollowing(const DisplayResolutionInfo &info, DisplayResolution target, uint64_t now,
                      float controller_scale = 1.0f) {
    if (!IsCurrent(info)) return false;
    auto &display = StateFor(info);
    if (!desktop_available || display.pending || !display.follow_enabled.value_or(false))
      return false;
    const auto closest = MatchControllerMode(info, target, controller_scale);
    if (!ValidDisplayResolution(closest)) return false;
    auto &follow = display.follow;
    if (follow && follow->mode == closest) {
      if (!follow->retry_at || now < *follow->retry_at) return false;
      if (!(info.current == follow->original)) {
        follow->retry_at.reset();
        return false;
      }
    } else {
      follow = FollowTarget{closest, info.current, 0, std::nullopt};
      display.failed = false;
    }
    return Begin(info, closest, now, true);
  }

  Display *RequestedDisplay(const DisplayResolutionChange &change) {
    const auto it = displays.find(change.display_key);
    if (it == displays.end()) return nullptr;
    const auto *slot = Find(change.display_id);
    if (slot && slot->display_key != change.display_key) return nullptr;
    auto &display = it->second;
    const auto &request = display.requested;
    if ((!display.pending && !(display.automatic && display.failed)) || !request.request_id ||
        request.request_id != change.request_id ||
        request.display_id != change.display_id || !(request.resolution == change.resolution))
      return nullptr;
    return &display;
  }

  std::optional<DisplayResolutionPreference> Complete(
      const DisplayResolutionChange &response, const std::vector<DisplayResolutionInfo> &actual,
      uint64_t now) {
    auto *display = RequestedDisplay(response);
    if (!display) return std::nullopt;
    const auto *found = FindResolutionDisplay(actual, response);
    const bool matched = found && found->current == response.resolution;
    if (found && (display->pending || matched)) {
      // Only the requested native display belongs to this transaction.
      for (auto &[_, info] : slots) {
        if (info.display_key != response.display_key) continue;
        info.current = found->current;
        info.pixel_size = found->pixel_size;
        info.desktop_scale = found->desktop_scale;
        if (!found->modes.empty()) info.modes = found->modes;
      }
    }
    if (display->automatic && !matched &&
        (response.accepted || !found || found->modes.empty())) {
      display->RetryableFailure(now);
      return std::nullopt;
    }
    display->requested.accepted = response.accepted;
    if (!display->automatic && response.accepted && !matched) return std::nullopt;
    display->pending = false;
    if (display->follow) display->follow->retry_at.reset();
    display->failed = !matched || (!display->automatic && !response.accepted);
    if (display->failed || display->automatic) return std::nullopt;
    return found->CurrentPreference();
  }

  void ConfirmFixed(const DisplayResolutionPreference &preference, bool saved) {
    displays.at(preference.display_key).SetPreference(false, saved);
  }

  bool desktop_available = true;

private:
  bool IsCurrent(const DisplayResolutionInfo &info) const {
    const auto *active = Find(info.display_id);
    return active && (active == &info || *active == info);
  }

  std::map<int, DisplayResolutionInfo> slots;
  std::map<std::string, Display> displays;
  uint64_t generation = 0;
  uint32_t next_request_id = 0;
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
