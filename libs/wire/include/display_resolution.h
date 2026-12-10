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
inline constexpr int kMaxDisplayScales = 32;

inline bool ValidDisplayScale(int scale) {
  return scale >= 50 && scale <= 1000;
}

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

// Persist the native identity, never the display's position in a session.
struct DisplayResolutionPreference {
  std::string display_key;
  DisplayResolution resolution;
  std::optional<DisplayResolution> pixel_size;
  std::optional<int> scale;
};

struct DisplayResolutionInfo {
  int display_id = 0;
  // Opaque native identity: reject requests for a replaced/hot-unplugged
  // screen.
  std::string display_key;
  DisplayResolution current;
  std::vector<DisplayResolution> modes;
  std::optional<DisplayResolution> pixel_size;
  std::optional<int> current_scale;
  std::vector<int> scales;
  DisplayResolutionPreference CurrentPreference() const {
    return {display_key, current, pixel_size, current_scale};
  }
  bool operator==(const DisplayResolutionInfo &other) const {
    return display_id == other.display_id && display_key == other.display_key &&
           current == other.current && modes == other.modes &&
           pixel_size == other.pixel_size &&
           current_scale == other.current_scale && scales == other.scales;
  }
};

struct DisplayResolutionChange {
  int display_id = 0;
  std::string display_key;
  DisplayResolution resolution;
  uint32_t request_id = 0;
  bool accepted = false;
  std::optional<int> scale;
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
         (!preference.pixel_size || ValidDisplayResolution(*preference.pixel_size)) &&
         (!preference.scale || ValidDisplayScale(*preference.scale));
}

inline bool SupportsDisplayResolution(const DisplayResolutionInfo &display,
                                      const DisplayResolutionChange &change) {
  return display.display_id == change.display_id &&
         display.display_key == change.display_key &&
         std::find(display.modes.begin(), display.modes.end(),
                   change.resolution) != display.modes.end() &&
         (!change.scale ||
          std::find(display.scales.begin(), display.scales.end(),
                    *change.scale) != display.scales.end());
}

} // namespace crossdesk

#endif
