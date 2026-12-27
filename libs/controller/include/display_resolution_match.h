/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-25
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_RESOLUTION_MATCH_H_
#define _DISPLAY_RESOLUTION_MATCH_H_

#include <display_resolution.h>
#include <limits>

namespace crossdesk {

struct DisplayMatchContext {
  std::optional<float> follow_scale;
  DisplayResolution physical_mode;
  DisplayResolution declined_virtual_mode;
  int declined_viewport_scale = 0;
};

struct DisplayMatch {
  DisplayResolution mode;
  bool virtual_follow;
  int viewport_scale;
};

inline DisplayResolution MatchControllerMode(const DisplayResolutionInfo &display,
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

// Stopping follow must select a mode the host can keep. A temporary viewport
// may only exist on the virtual output, even when it shares the monitor's key.
inline DisplayResolution FixedDisplayMode(const DisplayResolutionInfo &info,
                                          DisplayResolution physical_mode) {
  for (const auto mode : {info.current, physical_mode})
    if (std::find(info.modes.begin(), info.modes.end(), mode) != info.modes.end())
      return mode;
  return MatchControllerMode(info, info.current, info.desktop_scale);
}

// Desktop and mobile controllers must make the same choice for the same
// advertised capabilities. The caller owns request timing and confirmation.
inline std::optional<DisplayMatch> MatchControllerDisplay(
    const DisplayResolutionInfo &info, DisplayResolution target,
    DisplayMatchContext &display, float controller_scale, bool match_viewport,
    int viewport_scale, bool privacy_active) {
  // An extension has its own output. Its requested size is already in
  // host units, even when the default desktop uses a different DPI.
  if (info.independent_resize && match_viewport && ValidVirtualFollowResolution(target))
    return DisplayMatch{target, false, viewport_scale};
  if (viewport_scale && info.viewport_limit && ValidVirtualFollowResolution(target)) {
    // Xvfb cannot grow past its startup framebuffer. Fit both axes by
    // the same factor, so a large or portrait window keeps its aspect.
    const auto limit = *info.viewport_limit;
    const double fit = std::min({1.0, double(limit.width) / target.width,
                                 double(limit.height) / target.height});
    target = {int(target.width * fit + 0.5) & ~1, int(target.height * fit + 0.5) & ~1};
    viewport_scale = 1;
  }
  // A persistent VDD cannot be rebuilt like an extension. Match its actual
  // pixel sizes without applying either desktop's DPI to the video area.
  auto closest = info.viewport_follow == ViewportFollow::pixel_modes
      ? MatchControllerMode(info, target, info.desktop_scale)
      : MatchControllerMode(info, target, controller_scale, display.follow_scale);
  if (!ValidDisplayResolution(closest)) return std::nullopt;
  bool use_virtual = false;
  if (viewport_scale) {
    if (info.viewport_follow == ViewportFollow::none) return std::nullopt;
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
        if (info.virtual_follow && !info.viewport_limit) return std::nullopt;  // Keep an isolated privacy desktop.
      } else {
        display.declined_virtual_mode = {};
        closest = target;
        use_virtual = true;
      }
    }
  } else if (info.supports_virtual_follow) {
    // Desktop controllers supply the actual video rectangle in pixels.
    // A live VDD stays attached even when that size exists on the panel.
    const auto native = [&](DisplayResolution mode) {
      return std::find(info.modes.begin(), info.modes.end(), mode) != info.modes.end();
    };
    if (match_viewport && ValidVirtualFollowResolution(target)) {
      if (display.declined_virtual_mode == target) {
        if (info.virtual_follow) return std::nullopt;
      } else {
        display.declined_virtual_mode = {};
        return DisplayMatch{target, info.virtual_follow || !native(target), 0};
      }
    } else if (native(target)) {
      // Screen matching without a measured window still accounts for DPI.
      if (!SameDisplayAspect(closest, target)) closest = target;
    } else if (!SameDisplayAspect(display.physical_mode, target)) {
      if (ValidVirtualFollowResolution(target) && !(display.declined_virtual_mode == target))
        return DisplayMatch{target, true, 0};
    } else if (!SameDisplayAspect(closest, target) && native(display.physical_mode)) {
      closest = display.physical_mode;
    }
  }
  return DisplayMatch{closest, use_virtual, viewport_scale};
}

}  // namespace crossdesk

#endif
