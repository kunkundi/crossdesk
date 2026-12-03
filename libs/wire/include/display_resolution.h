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

inline bool ValidPrivacyFitMode(const DisplayResolution &mode) {
  // Maximum pixel budget of the desktop video stream.
  return mode.width >= 2 && mode.height >= 2 && mode.width <= 16384 && mode.height <= 16384 &&
         int64_t(mode.width) * mode.height <= 3840 * 2160;
}

// Persist the native identity, never the display's position in a session.
struct DisplayResolutionPreference {
  std::string display_key;
  DisplayResolution resolution;
  std::optional<DisplayResolution> pixel_size;
};

struct DisplayResolutionInfo {
  int display_id = 0;
  // Opaque native identity: reject requests for a replaced/hot-unplugged
  // screen.
  std::string display_key;
  DisplayResolution current;
  std::vector<DisplayResolution> modes;
  std::optional<DisplayResolution> pixel_size;
  bool privacy_auto_fit = false;
  DisplayResolutionPreference CurrentPreference() const {
    return {display_key, current, pixel_size};
  }
  bool operator==(const DisplayResolutionInfo &other) const {
    return display_id == other.display_id && display_key == other.display_key &&
           current == other.current && modes == other.modes && pixel_size == other.pixel_size &&
           privacy_auto_fit == other.privacy_auto_fit;
  }
};

struct DisplayResolutionChange {
  int display_id = 0;
  std::string display_key;
  DisplayResolution resolution;
  uint32_t request_id = 0;
  bool accepted = false;
  bool privacy_auto_fit = false;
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
  return (!change.privacy_auto_fit || (display.privacy_auto_fit && ValidPrivacyFitMode(change.resolution))) &&
         display.display_id == change.display_id &&
         display.display_key == change.display_key &&
         std::find(display.modes.begin(), display.modes.end(),
                   change.resolution) != display.modes.end();
}

} // namespace crossdesk

#endif
