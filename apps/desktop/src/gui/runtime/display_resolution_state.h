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
    bool virtual_follow = false;
    int viewport_scale = 0;
  };

  struct Display {
    uint64_t last_seen = 0;
    std::optional<bool> follow_enabled;
    bool save_failed = false;
    bool scale_save_failed = false;
    bool scale_checked = false;
    bool restoring_scale = false;
    DisplayResolutionChange requested;
    bool pending = false;
    bool failed = false;
    bool automatic = false;
    uint64_t request_tick = 0;
    std::optional<FollowTarget> follow;
    // Keep automatic matching from undoing a manual zoom by increasing the
    // pixel resolution in proportion to the new DPI.
    std::optional<float> follow_scale;
    DisplayResolution physical_mode;
    DisplayResolution declined_virtual_mode;
    int declined_viewport_scale = 0;

    bool ShowFailure() const { return failed && !(follow && follow->retry_at); }

    void SetPreference(bool enabled, bool saved) {
      // The user's choice is effective in this session even if the disk is full.
      follow_enabled = enabled;
      save_failed = !saved;
      requested = {};
      pending = failed = automatic = false;
      follow.reset();
      follow_scale.reset();
      declined_virtual_mode = {};
    }

    void RetryableFailure(uint64_t now) {
      if (!pending) return;
      pending = false;
      if (requested.virtual_follow && !requested.scale_percent) {
        // A driver failure or declined elevation should not repeatedly
        // interrupt the session. Try the best physical mode instead.
        declined_virtual_mode = requested.resolution;
        declined_viewport_scale = requested.viewport_scale;
        failed = false;
        follow.reset();
        return;
      }
      failed = true;
      static constexpr std::array<uint64_t, 3> delays_ms{1000, 2000, 5000};
      if (automatic && follow && follow->retries < delays_ms.size())
        follow->retry_at = now + delays_ms[follow->retries++];
    }

    bool Expire(uint64_t now) {
      if (!pending || now - request_tick < (automatic && requested.virtual_follow ? 30000 : 10000))
        return false;
      RetryableFailure(now);
      return true;
    }

    void Update(const DisplayResolutionInfo &actual, const DisplayResolutionInfo *previous,
                bool moved, uint64_t now) {
      Expire(now);
      // Check once on attachment, not on every host poll. A local scale
      // change during a session must not trigger a tug of war.
      if (!previous || moved || previous->virtual_follow != actual.virtual_follow ||
          (!pending && previous->scale_percentages != actual.scale_percentages))
        scale_checked = false;
      if (!previous || moved || previous->virtual_follow != actual.virtual_follow ||
          (!pending && previous->desktop_scale != actual.desktop_scale))
        follow_scale.reset();
      if (!actual.virtual_follow) physical_mode = actual.current;
      if (previous && previous->virtual_follow && !actual.virtual_follow && !pending &&
          follow && follow->virtual_follow) {
        // The host can retire the guard when a second viewer joins or
        // the output disappears. Do not immediately ask to isolate it again.
        declined_virtual_mode = follow->mode;
        declined_viewport_scale = follow->viewport_scale;
        follow.reset();
      }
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
      // Windows VDD uses pixel sizes (scale zero), but still requires a
      // captured-frame acknowledgement. Geometry can arrive before the reply.
      if (pending && (requested.virtual_follow || requested.viewport_scale)) return;
      if (!automatic || !follow || (!pending && !failed)) return;
      if ((actual.current == follow->mode && actual.virtual_follow == follow->virtual_follow) ||
          (!follow->virtual_follow && !(actual.current == follow->original))) {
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
      if (!info.modes.empty() || info.scale_percentages.size() > 1)
        slots.emplace(info.display_id, std::move(info));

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
      if (matches && display.pending && !display.automatic && !request.scale_percent &&
          !snapshot.virtual_follow && request.accepted && snapshot.current == request.resolution) {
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
      if (display.restoring_scale && (display.pending || display.failed)) {
        display.pending = display.failed = display.scale_checked = false;
        display.restoring_scale = false;
      }
      // A Windows host can reject a switch while locked without changing
      // its supported modes. Re-arm only interrupted automatic requests.
      if (display.automatic && (display.pending || display.failed)) {
        display.pending = display.failed = false;
        display.follow.reset();
      }
    }
  }

  bool Begin(const DisplayResolutionInfo &info, DisplayResolution mode, uint64_t now,
             bool automatic = false, bool virtual_follow = false, int viewport_scale = 0) {
    if (!IsCurrent(info)) return false;
    auto &display = StateFor(info);
    if (viewport_scale < 0 || viewport_scale > 2 || !ValidDisplayResolution(mode)) return false;
    const bool change_density = virtual_follow && viewport_scale && info.pixel_size &&
        *info.pixel_size != DisplayResolution{mode.width * viewport_scale, mode.height * viewport_scale};
    if (!desktop_available || display.pending ||
        (info.current == mode && info.virtual_follow == virtual_follow && !change_density))
      return false;
    if (virtual_follow) {
      const bool can_create = viewport_scale
          ? info.viewport_follow == ViewportFollow::headless ||
            info.viewport_follow == ViewportFollow::isolate ||
            info.viewport_follow == ViewportFollow::isolate_exact
          : info.supports_virtual_follow;
      if (!automatic || !can_create || !ValidVirtualFollowResolution(mode))
        return false;
    } else if (std::find(info.modes.begin(), info.modes.end(), mode) == info.modes.end()) {
      return false;
    }
    auto &request = StartRequest(info, now, automatic);
    request.resolution = mode;
    request.virtual_follow = virtual_follow;
    request.viewport_scale = viewport_scale;
    return true;
  }

  bool BeginScale(const DisplayResolutionInfo &info, int percent, uint64_t now,
                  bool restoring = false) {
    if (!IsCurrent(info) || !desktop_available) return false;
    auto &display = StateFor(info);
    if (display.pending || (restoring && display.scale_checked)) return false;
    if (restoring) display.scale_checked = true;
    if (!info.SupportsScale(percent) || info.ScalePercent() == percent) return false;
    if (display.follow_enabled.value_or(false) && !display.follow_scale)
      display.follow_scale = info.desktop_scale;
    auto &request = StartRequest(info, now, false);
    display.scale_checked = true;
    display.restoring_scale = restoring;
    request.virtual_follow = info.virtual_follow;
    request.scale_percent = percent;
    return true;
  }

  static DisplayResolution MatchControllerMode(const DisplayResolutionInfo &display,
                                               DisplayResolution target,
                                               float controller_scale = 1.0f,
                                               std::optional<float> follow_scale = {}) {
    if (!ValidDisplayResolution(target)) return {};
    // Compare logical desktop sizes without rounding fractional DPI ratios.
    const double ratio = double(follow_scale.value_or(display.desktop_scale)) / controller_scale;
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
                      float controller_scale = 1.0f, bool match_viewport = false, int viewport_scale = 0,
                      bool privacy_active = false) {
    if (!IsCurrent(info)) return false;
    auto &display = StateFor(info);
    if (!desktop_available || display.pending || !display.follow_enabled.value_or(false))
      return false;
    if (viewport_scale && info.viewport_limit && ValidVirtualFollowResolution(target)) {
      // Xvfb cannot grow past its startup framebuffer. Fit both axes by
      // the same factor, so a large or portrait window keeps its aspect.
      const auto limit = *info.viewport_limit;
      const double fit = std::min({1.0, double(limit.width) / target.width,
                                   double(limit.height) / target.height});
      target = {int(target.width * fit + 0.5) & ~1, int(target.height * fit + 0.5) & ~1};
      viewport_scale = 1;
    }
    auto closest = MatchControllerMode(info, target, controller_scale, display.follow_scale);
    if (!ValidDisplayResolution(closest)) return false;
    bool use_virtual = false;
    if (viewport_scale) {
      if (info.viewport_follow == ViewportFollow::none) return false;
      const bool headless = info.viewport_follow == ViewportFollow::headless;
      const bool can_isolate = info.viewport_follow == ViewportFollow::isolate;
      // Reuse a headless screen's native 1x modes. A different backing
      // density or a nonstandard aspect needs a temporary output.
      const bool native = std::find(info.modes.begin(), info.modes.end(), target) != info.modes.end();
      const bool needs_backing = !info.viewport_limit && (info.virtual_follow || viewport_scale == 2);
      // EVDI can set the exact logical size even when a physical mode
      // has the same aspect ratio. Keep the output alive across resizes.
      const bool needs_output =
          (info.viewport_follow == ViewportFollow::isolate_exact &&
           (!native || info.virtual_follow || (privacy_active && !(target == info.current)))) ||
          (headless && (!native || needs_backing)) ||
          (can_isolate && (info.virtual_follow || (!native && !SameDisplayAspect(closest, target) &&
                                                  !SameDisplayAspect(display.physical_mode, target))));
      if (native && !needs_output) closest = target;
      if (needs_output && (info.viewport_limit ? FitsVirtualFramebuffer(target, *info.viewport_limit)
                                               : ValidVirtualFollowResolution(target))) {
        if (display.declined_virtual_mode == target &&
            display.declined_viewport_scale == viewport_scale) {
          if (info.virtual_follow && !info.viewport_limit) return false;  // Keep an isolated privacy desktop.
        } else {
          display.declined_virtual_mode = {};
          closest = target;
          use_virtual = true;
        }
      }
    } else if (info.supports_virtual_follow) {
      // Compare with the physical desktop even while the virtual output
      // fills the stream. Comparing with the latter would undo the switch.
      const bool mismatch = !SameDisplayAspect(display.physical_mode, target);
      const auto native = [&](DisplayResolution mode) {
        return std::find(info.modes.begin(), info.modes.end(), mode) != info.modes.end();
      };
      if (match_viewport && info.virtual_follow && ValidVirtualFollowResolution(target)) {
        // Keep the existing VDD for a resize, including sizes that are
        // native to the inactive physical monitor. Do not unplug a shared
        // privacy display by following a rejected resize with a fixed mode.
        if (display.declined_virtual_mode == target) return false;
        display.declined_virtual_mode = {};
        closest = target;
        use_virtual = true;
      } else if (native(target)) {
        // Preserve DPI matching when it already fills the screen. This
        // decision must be stable after the physical mode has changed.
        if (!SameDisplayAspect(closest, target)) closest = target;
      } else if (mismatch && ValidVirtualFollowResolution(target) &&
                 !(display.declined_virtual_mode == target)) {
        closest = target;
        use_virtual = true;
      } else if (!mismatch && !SameDisplayAspect(closest, target) && native(display.physical_mode)) {
        // Keep a matching physical mode if one already fits the controller.
        closest = display.physical_mode;
      }
    }
    auto &follow = display.follow;
    if (follow && follow->mode == closest && follow->virtual_follow == use_virtual &&
        follow->viewport_scale == viewport_scale) {
      if (!follow->retry_at || now < *follow->retry_at) return false;
      if (!(info.current == follow->original)) {
        follow->retry_at.reset();
        return false;
      }
    } else {
      follow = FollowTarget{closest, info.current, 0, std::nullopt, use_virtual, viewport_scale};
      display.failed = false;
    }
    return Begin(info, closest, now, true, use_virtual, viewport_scale);
  }

  Display *RequestedDisplay(const DisplayResolutionChange &change) {
    const auto it = displays.find(change.display_key);
    if (it == displays.end()) return nullptr;
    const auto *slot = Find(change.display_id);
    if (slot && slot->display_key != change.display_key) return nullptr;
    auto &display = it->second;
    const auto &request = display.requested;
    if ((!display.pending && !(display.automatic && display.failed)) || !request.request_id ||
        request.request_id != change.request_id || request.viewport_scale != change.viewport_scale ||
        request.scale_percent != change.scale_percent ||
        request.virtual_follow != change.virtual_follow ||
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
    const bool needs_capture = response.virtual_follow || response.viewport_scale;
    const bool matched = found && found->virtual_follow == response.virtual_follow &&
        (response.scale_percent ? found->SupportsScale(response.scale_percent) &&
                                  found->ScalePercent() == response.scale_percent
                                : (!needs_capture || response.accepted) && found->current == response.resolution);
    if (found && (display->pending || matched)) {
      if (!found->virtual_follow) display->physical_mode = found->current;
      // Only the requested native display belongs to this transaction.
      for (auto &[_, info] : slots) {
        if (info.display_key != response.display_key) continue;
        if (info.virtual_follow != found->virtual_follow) display->scale_checked = false;
        info.current = found->current;
        info.pixel_size = found->pixel_size;
        info.desktop_scale = found->desktop_scale;
        info.scale_percent = found->scale_percent;
        info.scale_percentages = found->scale_percentages;
        info.supports_virtual_follow = found->supports_virtual_follow;
        info.virtual_follow = found->virtual_follow;
        info.viewport_follow = found->viewport_follow;
        info.viewport_limit = found->viewport_limit;
        if (!found->modes.empty()) info.modes = found->modes;
      }
    }
    if (response.scale_percent) {
      display->pending = false;
      display->failed = !response.accepted || !matched;
      return std::nullopt;  // Never save a scale change as a fixed resolution.
    }
    if (display->automatic && !matched &&
        (response.virtual_follow || response.accepted || !found || found->modes.empty())) {
      display->RetryableFailure(now);
      return std::nullopt;
    }
    display->requested.accepted = response.accepted;
    if (!display->automatic && response.accepted && !matched) return std::nullopt;
    display->pending = false;
    if (display->follow) display->follow->retry_at.reset();
    display->failed = !matched || (!display->automatic && !response.accepted);
    // A viewport resize can recreate the virtual output under the same key.
    if (matched && response.virtual_follow) display->scale_checked = false;
    if (display->failed || display->automatic) return std::nullopt;
    return found->CurrentPreference();
  }

  void ConfirmFixed(const DisplayResolutionPreference &preference, bool saved) {
    displays.at(preference.display_key).SetPreference(false, saved);
  }

  bool desktop_available = true;

private:
  DisplayResolutionChange &StartRequest(const DisplayResolutionInfo &info, uint64_t now, bool automatic) {
    auto &display = StateFor(info);
    if (++next_request_id == 0) ++next_request_id;
    display.requested = {info.display_id, info.display_key, {}, next_request_id};
    if (display.follow) display.follow->retry_at.reset();
    display.automatic = automatic;
    display.restoring_scale = false;
    display.pending = true;
    display.failed = false;
    display.request_tick = now;
    return display.requested;
  }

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
