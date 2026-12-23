/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-22
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _FOLLOW_CONTROLLER_RESOLUTION_H_
#define _FOLLOW_CONTROLLER_RESOLUTION_H_

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include <display_resolution.h>
#include <remote_action.h>

namespace crossdesk {

struct FollowResolutionDecision {
  enum class Kind {
    unavailable,
    exact_match,
    hardware_limited,
  };

  Kind kind = Kind::unavailable;
  DisplayResolution target{};
  DisplayResolution max_mode{};
  bool max_below_local = false;
};

inline FollowResolutionDecision EvaluateFollowControllerResolution(
    const DisplayResolutionInfo& display, DisplayResolution local) {
  FollowResolutionDecision decision{};
  if (display.modes.empty() || !ValidDisplayResolution(local)) {
    return decision;
  }

  auto area_of = [](const DisplayResolution& mode) {
    return int64_t(mode.width) * int64_t(mode.height);
  };
  auto better_max = [&](const DisplayResolution& a,
                        const DisplayResolution& b) {
    const int64_t area_a = area_of(a);
    const int64_t area_b = area_of(b);
    return area_a != area_b ? area_a > area_b : a.width > b.width;
  };

  DisplayResolution max_mode = display.modes.front();
  bool has_exact = false;
  DisplayResolution exact_mode{};
  for (const auto& mode : display.modes) {
    if (!ValidDisplayResolution(mode)) continue;
    if (better_max(mode, max_mode)) max_mode = mode;
    if (mode.width == local.width && mode.height == local.height) {
      has_exact = true;
      exact_mode = mode;
    }
  }
  if (!ValidDisplayResolution(max_mode)) return decision;

  decision.max_mode = max_mode;
  if (has_exact) {
    decision.kind = FollowResolutionDecision::Kind::exact_match;
    decision.target = exact_mode;
    decision.max_below_local = false;
    return decision;
  }

  const double local_ratio = double(local.width) / double(local.height);
  const int64_t local_area = area_of(local);
  constexpr double kAspectTolerance = 0.03;

  bool has_same_aspect_le = false;
  DisplayResolution best_same_aspect_le{};
  bool has_same_aspect_gt = false;
  DisplayResolution best_same_aspect_gt{};

  for (const auto& mode : display.modes) {
    if (!ValidDisplayResolution(mode)) continue;
    const double ratio = double(mode.width) / double(mode.height);
    if (std::abs(ratio - local_ratio) > kAspectTolerance) continue;
    const int64_t area = area_of(mode);
    if (area <= local_area) {
      if (!has_same_aspect_le || better_max(mode, best_same_aspect_le)) {
        has_same_aspect_le = true;
        best_same_aspect_le = mode;
      }
    } else {
      if (!has_same_aspect_gt || better_max(best_same_aspect_gt, mode)) {
        has_same_aspect_gt = true;
        best_same_aspect_gt = mode;
      }
    }
  }

  decision.kind = FollowResolutionDecision::Kind::hardware_limited;
  if (has_same_aspect_le) {
    decision.target = best_same_aspect_le;
  } else if (has_same_aspect_gt) {
    decision.target = best_same_aspect_gt;
  } else {
    decision.target = max_mode;
  }
  decision.max_below_local =
      max_mode.width < local.width || max_mode.height < local.height;
  return decision;
}

struct DisplayRectBounds {
  int left = 0;
  int top = 0;
  int right = 0;
  int bottom = 0;
  int width() const { return right - left; }
  int height() const { return bottom - top; }
};

inline std::string NormalizeDisplayDeviceName(std::string_view name) {
  if (name.size() >= 4 &&
      (name.substr(0, 4) == "\\\\.\\" || name.substr(0, 4) == "\\\\?\\")) {
    name.remove_prefix(4);
  }
  std::string out;
  out.reserve(name.size());
  for (unsigned char ch : name) {
    out.push_back(static_cast<char>(std::tolower(ch)));
  }
  return out;
}

inline bool SameDisplayDeviceName(std::string_view a, std::string_view b) {
  const std::string na = NormalizeDisplayDeviceName(a);
  const std::string nb = NormalizeDisplayDeviceName(b);
  return !na.empty() && na == nb;
}

inline std::vector<DisplayRectBounds> ComputeInPlaceReplacementLayout(
    const std::vector<DisplayRectBounds>& monitors, size_t replace_idx,
    int new_w, int new_h) {
  std::vector<DisplayRectBounds> result = monitors;
  if (replace_idx >= monitors.size() || new_w <= 0 || new_h <= 0) {
    return result;
  }

  const DisplayRectBounds orig = monitors[replace_idx];
  const bool is_primary = orig.left == 0 && orig.top == 0;

  if (monitors.size() == 1 || is_primary) {
    result[replace_idx] = {0, 0, new_w, new_h};
    const int dx = new_w - orig.width();
    const int dy = new_h - orig.height();
    for (size_t i = 0; i < monitors.size(); ++i) {
      if (i == replace_idx) continue;
      if (monitors[i].left >= orig.right && dx > 0) {
        result[i].left += dx;
        result[i].right += dx;
      } else if (monitors[i].top >= orig.bottom && dy > 0) {
        result[i].top += dy;
        result[i].bottom += dy;
      }
    }
    return result;
  }

  // Locate nearest kept monitor as the placement anchor.
  size_t anchor_idx = (replace_idx == 0) ? 1 : 0;
  int64_t best_gap = std::numeric_limits<int64_t>::max();
  for (size_t i = 0; i < monitors.size(); ++i) {
    if (i == replace_idx) continue;
    const auto& m = monitors[i];
    int64_t gx = 0;
    if (orig.right <= m.left) {
      gx = int64_t(m.left) - orig.right;
    } else if (orig.left >= m.right) {
      gx = int64_t(orig.left) - m.right;
    }
    int64_t gy = 0;
    if (orig.bottom <= m.top) {
      gy = int64_t(m.top) - orig.bottom;
    } else if (orig.top >= m.bottom) {
      gy = int64_t(orig.top) - m.bottom;
    }
    const int64_t gap = gx + gy;
    if (gap < best_gap) {
      best_gap = gap;
      anchor_idx = i;
    }
  }

  const DisplayRectBounds anchor = monitors[anchor_idx];
  int new_left = orig.left;
  int new_top = orig.top;
  if (orig.right <= anchor.left) {
    new_left = orig.right - new_w;
    new_top = orig.top;
  } else if (orig.left >= anchor.right) {
    new_left = orig.left;
    new_top = orig.top;
  } else if (orig.bottom <= anchor.top) {
    new_left = orig.left;
    new_top = orig.bottom - new_h;
  } else if (orig.top >= anchor.bottom) {
    new_left = orig.left;
    new_top = orig.top;
  }

  result[replace_idx] = {new_left, new_top, new_left + new_w, new_top + new_h};

  // Safety pass: never leave overlapping monitors.
  bool overlaps = false;
  int max_right = std::numeric_limits<int>::min();
  for (size_t i = 0; i < monitors.size(); ++i) {
    if (i == replace_idx) continue;
    const auto& m = result[i];
    if (m.right > max_right) max_right = m.right;
    if (result[replace_idx].left < m.right &&
        result[replace_idx].right > m.left &&
        result[replace_idx].top < m.bottom &&
        result[replace_idx].bottom > m.top) {
      overlaps = true;
    }
  }
  if (overlaps && max_right != std::numeric_limits<int>::min()) {
    result[replace_idx] = {max_right, orig.top, max_right + new_w,
                           orig.top + new_h};
  }
  return result;
}

// True when selecting "Follow remote" should send SuperScreenCommandFlag::disable
// to unload any active/starting/pending Super Screen (whether started via in-place
// follow replacement or standalone Super Screen) and restore physical monitors.
inline bool ShouldDisableSuperScreenOnRestoreRemote(
    bool super_screen_status_received, SuperScreenState state,
    bool super_screen_pending, bool follow_initiated_super_screen) {
  if (super_screen_pending || follow_initiated_super_screen) return true;
  if (!super_screen_status_received) return false;
  return state == SuperScreenState::active ||
         state == SuperScreenState::starting;
}

}  // namespace crossdesk

#endif
