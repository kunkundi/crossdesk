/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_RESOLUTION_H_
#define _DISPLAY_RESOLUTION_H_

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace crossdesk {

inline constexpr int kMaxResolutionDisplays = 32;
inline constexpr int kMaxDisplayResolutionModes = 256;
inline constexpr int kMaxDisplayScaleOptions = 32;

struct DisplayResolution {
  int width = 0;
  int height = 0;
  bool operator==(const DisplayResolution &other) const {
    return width == other.width && height == other.height;
  }
};

inline bool ValidDisplayResolution(const DisplayResolution &mode) {
  return mode.width > 0 && mode.height > 0 && mode.width <= 32768 &&
         mode.height <= 32768;
}

inline bool ValidVirtualFollowResolution(DisplayResolution mode) {
  // A controller supplies this size before the driver can enumerate it.
  // Use the same bounds and alignment as VDD and the desktop video receiver.
  return mode.width > 0 && mode.height > 0 && mode.width <= 16384 &&
         mode.height <= 16384 && mode.width % 2 == 0 && mode.height % 2 == 0;
}

inline bool FitsVirtualFramebuffer(DisplayResolution mode, DisplayResolution limit) {
  // Match the minimum dimensions accepted at virtual desktop startup.
  return ValidVirtualFollowResolution(mode) && mode.width >= 320 && mode.height >= 320 &&
         mode.width <= limit.width && mode.height <= limit.height;
}

inline bool SameDisplayAspect(DisplayResolution a, DisplayResolution b) {
  // Ignore sub-pixel differences such as 1366x768 vs 1920x1080.
  const int64_t delta = int64_t(a.width) * b.height - int64_t(b.width) * a.height;
  const int tolerance = std::max({a.width, a.height, b.width, b.height});
  return delta >= -tolerance && delta <= tolerance;
}

inline bool ValidDesktopScale(double scale) {
  return scale >= 1.0 && scale <= 5.0;
}

// Persist the native identity, never the display's position in a session.
struct DisplayResolutionPreference {
  std::string display_key;
  DisplayResolution resolution;
  std::optional<DisplayResolution> pixel_size;
};

// Most window targets are logical desktop units. A headless Windows VDD
// matches the video rectangle in pixels using only its enumerated modes.
enum class ViewportFollow { none, modes, headless, isolate, isolate_exact, pixel_modes };

struct DisplayResolutionInfo {
  int display_id = 0;
  // Opaque native identity: reject requests for a replaced/hot-unplugged
  // screen.
  std::string display_key;
  DisplayResolution current;
  std::vector<DisplayResolution> modes;
  std::optional<DisplayResolution> pixel_size;
  // Mode units per logical desktop unit. macOS modes already use points.
  // This is live monitor state and must stay out of fixed-mode preferences.
  float desktop_scale = 1.0f;
  // An isolated virtual output temporarily carries this physical slot.
  // The key and fixed choices still refer to the original monitor.
  bool supports_virtual_follow = false;
  bool virtual_follow = false;

  ViewportFollow viewport_follow = ViewportFollow::none;
  // A preallocated virtual framebuffer can resize in place, up to this
  // logical size. Its fixed modes remain usable while following a window.
  std::optional<DisplayResolution> viewport_limit;
  // Empty on read-only displays and older hosts. Steps need not be uniform.
  std::vector<int> scale_percentages;
  // A logical mode (macOS) or font DPI (X11) can change independently of
  // the ratio used to match controller resolutions.
  int scale_percent = 0;

  // Independent virtual desktop. Changing its size never isolates a panel.
  bool independent_resize = false;

  bool UsesLogicalViewport() const {
    return viewport_follow != ViewportFollow::none && viewport_follow != ViewportFollow::pixel_modes;
  }
  int ScalePercent() const { return scale_percent ? scale_percent : int(desktop_scale * 100 + 0.5f); }
  bool SupportsScale(int percent) const {
    return std::binary_search(scale_percentages.begin(), scale_percentages.end(), percent);
  }

  DisplayResolutionPreference CurrentPreference() const {
    return {display_key, current, pixel_size};
  }
  bool operator==(const DisplayResolutionInfo &other) const {
    return display_id == other.display_id && display_key == other.display_key &&
           current == other.current && modes == other.modes && pixel_size == other.pixel_size &&
           desktop_scale == other.desktop_scale &&
           supports_virtual_follow == other.supports_virtual_follow &&
           virtual_follow == other.virtual_follow && viewport_follow == other.viewport_follow &&
           viewport_limit == other.viewport_limit && scale_percentages == other.scale_percentages &&
           scale_percent == other.scale_percent && independent_resize == other.independent_resize;
  }
};

struct DisplayResolutionChange {
  int display_id = 0;
  std::string display_key;
  DisplayResolution resolution;
  uint32_t request_id = 0;
  bool accepted = false;
  bool virtual_follow = false;
  // Optional window sizes to advertise when provisioning a temporary VDD.
  // The driver reads its mode table only once, at device creation.
  std::vector<DisplayResolution> viewport_modes;
  // Nonzero only with negotiated logical viewport matching. The requested
  // density is a hint. The reply's pixel_size reports the actual backing.
  int viewport_scale = 0;
  // A scale-only request has no resolution. virtual_follow identifies the
  // expected output, so a delayed request cannot switch to the physical panel.
  int scale_percent = 0;
};

// JSON-free boundary for native bridges that do not expose the JSON library.
bool ParseDisplayResolutionPreferences(
    const std::string &text, std::vector<DisplayResolutionPreference> &result);

inline bool ValidDisplayResolutionPreference(
    const DisplayResolutionPreference &preference) {
  return !preference.display_key.empty() &&
         preference.display_key.size() <= 1024 &&
         preference.display_key.find('\0') == std::string::npos &&
         ValidDisplayResolution(preference.resolution) &&
         (!preference.pixel_size || ValidDisplayResolution(*preference.pixel_size));
}

inline bool SupportsDisplayResolution(const DisplayResolutionInfo &display,
                                      const DisplayResolutionChange &change) {
  return display.display_id == change.display_id &&
         display.display_key == change.display_key &&
         std::find(display.modes.begin(), display.modes.end(),
                   change.resolution) != display.modes.end();
}

} // namespace crossdesk

#endif
