/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_RESOLUTION_MAC_H_
#define _DISPLAY_RESOLUTION_MAC_H_

#include <ColorSync/ColorSync.h>
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/graphics/IOGraphicsTypes.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <tuple>

#include "display_info.h"
#include "display_topology_mac.h"
#include "../virtual_display/headless_display.h"
#include <display_resolution.h>

namespace crossdesk {

inline std::mutex mac_display_mode_mutex;

inline DisplayResolution MacDisplayResolution(CGDisplayModeRef mode) {
  if (!mode)
    return {};
  // Desktop dimensions shown in the resolution picker.
  const auto width = CGDisplayModeGetWidth(mode);
  const auto height = CGDisplayModeGetHeight(mode);
  if (width > 32768 || height > 32768)
    return {};
  return {int(width), int(height)};
}

inline std::optional<DisplayResolution> MacDisplayPixelSize(CGDisplayModeRef mode) {
  if (!mode) return std::nullopt;
  const auto width = CGDisplayModeGetPixelWidth(mode);
  const auto height = CGDisplayModeGetPixelHeight(mode);
  if (!width || !height || width > 32768 || height > 32768) return std::nullopt;
  return DisplayResolution{int(width), int(height)};
}

inline std::string MacDisplayUuid(CGDirectDisplayID id) {
  CFUUIDRef uuid = CGDisplayCreateUUIDFromDisplayID(id);
  if (!uuid)
    return {};
  CFStringRef uuid_string = CFUUIDCreateString(nullptr, uuid);
  CFRelease(uuid);
  if (!uuid_string)
    return {};
  char value[128]{};
  const bool valid = CFStringGetCString(uuid_string, value, sizeof(value),
                                        kCFStringEncodingUTF8);
  CFRelease(uuid_string);
  return valid ? value : "";
}

inline bool ResolveMacResolutionDisplay(const DisplayInfo &display,
                                        CGDirectDisplayID &id,
                                        std::string &key,
                                        std::string *uuid = nullptr) {
  id = static_cast<CGDirectDisplayID>(
      reinterpret_cast<uintptr_t>(display.handle));
  // A retired ID can return UINT32_MAX for both queries. Requesting its
  // UUID then produces an "Invalid display" error in SkyLight on every poll.
  if (!id || CGDisplayIsOnline(id) != 1 || CGDisplayIsActive(id) != 1)
    return false;
  if (MacHeadlessDisplay::IsExtension(id)) {
    // WindowServer assigns a new UUID when the mode table is replaced.
    key = "CrossDeskMac/Extended";
    if (uuid) uuid->clear();
    return true;
  }
  auto value = MacDisplayUuid(id);
  if (value.empty()) return false;
  // Keep the instance ID for live requests, rollback and unplug detection.
  key = std::to_string(id) + "|" + value;
  if (uuid) *uuid = std::move(value);
  return true;
}

// Choices() borrows its mode references from this object.
class MacResolutionModes {
public:
  explicit MacResolutionModes(CGDirectDisplayID display)
      : current(CGDisplayCopyDisplayMode(display)) {
    // The default enumeration can omit the active Retina scaling modes.
    const void *key = kCGDisplayShowDuplicateLowResolutionModes;
    const void *value = kCFBooleanTrue;
    CFDictionaryRef options = CFDictionaryCreate(
        nullptr, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);
    modes_ = CGDisplayCopyAllDisplayModes(display, options);
    if (options)
      CFRelease(options);
  }
  ~MacResolutionModes() {
    if (modes_)
      CFRelease(modes_);
    if (current)
      CGDisplayModeRelease(current);
  }
  MacResolutionModes(const MacResolutionModes &) = delete;
  MacResolutionModes &operator=(const MacResolutionModes &) = delete;

  std::vector<CGDisplayModeRef> Choices(
      std::optional<DisplayResolution> pixel_size = std::nullopt,
      bool prefer_retina = false) const {
    std::vector<CGDisplayModeRef> result;
    const auto current_size = MacDisplayResolution(current);
    if (!modes_ || !ValidDisplayResolution(current_size))
      return result;
    const double scale = prefer_retina ? 2.0
        : double(CGDisplayModeGetPixelWidth(current)) / CGDisplayModeGetWidth(current);
    const double refresh = CGDisplayModeGetRefreshRate(current);
    const auto rank = [&](CGDisplayModeRef mode) {
      return std::make_tuple(
          std::abs(double(CGDisplayModeGetPixelWidth(mode)) /
                       CGDisplayModeGetWidth(mode) -
                   scale),
          std::abs(CGDisplayModeGetRefreshRate(mode) - refresh),
          CGDisplayModeGetIODisplayModeID(mode) !=
              CGDisplayModeGetIODisplayModeID(current));
    };
    std::map<std::pair<int, int>, CGDisplayModeRef> unique;
    const auto current_key = std::make_pair(current_size.width, current_size.height);
    const bool include_current = !pixel_size || MacDisplayPixelSize(current) == pixel_size;
    if (include_current) unique.emplace(current_key, current);
    for (CFIndex index = 0; index < CFArrayGetCount(modes_); ++index) {
      auto mode = static_cast<CGDisplayModeRef>(
          const_cast<void *>(CFArrayGetValueAtIndex(modes_, index)));
      const auto size = MacDisplayResolution(mode);
      const auto flags = CGDisplayModeGetIOFlags(mode);
      if ((pixel_size && !(MacDisplayPixelSize(mode) == pixel_size)) ||
          !ValidDisplayResolution(size) ||
          !CGDisplayModeIsUsableForDesktopGUI(mode) ||
          (flags & (kDisplayModeInterlacedFlag | kDisplayModeStretchedFlag)))
        continue;
      const auto key = std::make_pair(size.width, size.height);
      auto found = unique.find(key);
      // Prefer the current Retina density and then the closest refresh rate.
      if (found == unique.end() || rank(mode) < rank(found->second))
        unique[key] = mode;
    }
    for (auto it = unique.rbegin(); it != unique.rend(); ++it) {
      result.push_back(it->second);
      if (result.size() == kMaxDisplayResolutionModes) {
        // Keep the active mode selectable even when the wire limit truncates the list.
        if (include_current && it->first > current_key)
          result.back() = current;
        break;
      }
    }
    return result;
  }

  // Retina backing pixels can exceed the panel's native size. Express UI
  // size relative to the panel, keeping the current aspect and notch layout.
  std::map<int, CGDisplayModeRef> ScaleChoices(const std::vector<CGDisplayModeRef>& choices) const {
    const auto size = MacDisplayResolution(current);
    int native = 0, widest = 0;
    for (auto mode : choices) {
      const auto points = MacDisplayResolution(mode);
      if (!SameDisplayAspect(points, size)) continue;
      widest = std::max(widest, points.width);
      if (CGDisplayModeGetIOFlags(mode) & kDisplayModeNativeFlag) {
        if (auto pixels = MacDisplayPixelSize(mode)) native = std::max(native, pixels->width);
      }
    }
    // Virtual displays and some external panels have no native flag.
    const int reference = native ? native : widest;
    std::map<int, CGDisplayModeRef> steps;
    for (auto mode : choices) {
      const auto points = MacDisplayResolution(mode);
      if (!SameDisplayAspect(points, size)) continue;
      const int percent = int(std::lround(100.0 * reference / points.width));
      if (percent < 100 || percent > 500) continue;
      if (points == size) steps[percent] = current;
      else steps.emplace(percent, mode);
    }
    if (steps.size() < 2 || steps.size() > kMaxDisplayScaleOptions ||
        std::none_of(steps.begin(), steps.end(), [&](auto entry) { return entry.second == current; }))
      return {};
    return steps;
  }

  // Change only refresh rate on CrossDesk's own headless display.
  CGDisplayModeRef AtRefreshRate(int hz) const {
    if (!current || !modes_) return nullptr;
    const auto size = MacDisplayResolution(current);
    const auto pixels = MacDisplayPixelSize(current);
    for (CFIndex i = 0; i < CFArrayGetCount(modes_); ++i) {
      auto mode = static_cast<CGDisplayModeRef>(
          const_cast<void *>(CFArrayGetValueAtIndex(modes_, i)));
      if (MacDisplayResolution(mode) == size && MacDisplayPixelSize(mode) == pixels &&
          std::abs(CGDisplayModeGetRefreshRate(mode) - hz) < 0.5)
        return mode;
    }
    return nullptr;
  }

  CGDisplayModeRef current;

private:
  CFArrayRef modes_;
};

inline std::vector<DisplayResolutionInfo>
QueryMacDisplayResolutions(const std::vector<DisplayInfo> &displays) {
  std::vector<DisplayResolutionInfo> result;
  std::map<CGDirectDisplayID, std::string> uuids;
  for (int index = 0;
       index < int(displays.size()) && index < kMaxResolutionDisplays;
       ++index) {
    DisplayResolutionInfo info;
    info.display_id = index;
    CGDirectDisplayID id = 0;
    if (!ResolveMacResolutionDisplay(displays[index], id, info.display_key, &info.preference_key))
      continue;
    if (!info.preference_key.empty()) uuids.emplace(id, info.preference_key);
    MacResolutionModes modes(id);
    info.current = MacDisplayResolution(modes.current);
    info.pixel_size = MacDisplayPixelSize(modes.current);
    if (!ValidDisplayResolution(info.current)) {
      // Newly registered virtual displays can already be capturable
      // while CoreGraphics still withholds their mode list.
      if (!MacHeadlessDisplay::NameFor(id) && !MacHeadlessDisplay::IsExtension(id)) continue;
      const auto bounds = CGDisplayBounds(id);
      if (CGRectIsEmpty(bounds)) continue;
      info.current = {int(bounds.size.width), int(bounds.size.height)};
      if (!ValidDisplayResolution(info.current)) continue;
      info.modes.push_back(info.current);
    }
    const auto choices = modes.Choices();
    for (auto mode : choices)
      info.modes.push_back(MacDisplayResolution(mode));
    if (CGDisplayIsInMirrorSet(id) == 0) {
      for (auto [percent, mode] : modes.ScaleChoices(choices)) {
        info.scale_percentages.push_back(percent);
        if (mode == modes.current) info.scale_percent = percent;
      }
    }
    result.push_back(std::move(info));
  }
  // Include online screens omitted by capture (e.g. sleeping or mirrored
  // panels). Without a complete snapshot, keep exact instance matching.
  std::vector<CGDirectDisplayID> online;
  bool complete = GetMacOnlineDisplays(online);
  std::map<std::string, int> counts;
  for (const auto id : online) {
    auto &uuid = uuids[id];
    if (uuid.empty() && CGDisplayIsOnline(id) == 1) uuid = MacDisplayUuid(id);
    if (uuid.empty()) complete = false;
    else ++counts[uuid];
  }
  // A captured ID that vanished during enumeration also invalidates the snapshot.
  if (uuids.size() != online.size()) complete = false;
  for (auto &info : result)
    if (!info.preference_key.empty() && (!complete || counts[info.preference_key] != 1))
      info.preference_key = std::string(kMacDisplayInstancePrefix) + info.display_key;
  return result;
}

inline bool ApplyMacDisplayResolution(const std::vector<DisplayInfo> &displays,
                                      const DisplayResolutionChange &change,
                                      std::optional<DisplayResolution> pixel_size = std::nullopt) {
  if (change.display_id < 0 || change.display_id >= int(displays.size()) ||
      (!change.scale_percent && !ValidDisplayResolution(change.resolution)))
    return false;
  CGDirectDisplayID id = 0;
  std::string key;
  if (!ResolveMacResolutionDisplay(displays[change.display_id], id, key) ||
      key != change.display_key)
    return false;
  MacResolutionModes modes(id);
  auto requested = change.resolution;
  if (change.scale_percent) {
    if (CGDisplayIsInMirrorSet(id) != 0) return false;
    const auto steps = modes.ScaleChoices(modes.Choices(std::nullopt, true));
    const auto step = steps.find(change.scale_percent);
    if (step == steps.end()) return false;
    requested = MacDisplayResolution(step->second);
    pixel_size = MacDisplayPixelSize(step->second);
  }
  const auto matches = [&](CGDisplayModeRef mode) {
    return MacDisplayResolution(mode) == requested &&
           (!pixel_size || MacDisplayPixelSize(mode) == pixel_size);
  };
  if (matches(modes.current)) return true;
  for (auto mode : modes.Choices(pixel_size)) {
    if (!(MacDisplayResolution(mode) == requested))
      continue;
    // A synchronous, application-lifetime change; never persist remote choices
    // in the user's permanent display configuration.
    if (CGDisplaySetDisplayMode(id, mode, nullptr) != kCGErrorSuccess)
      return false;
    CGDisplayModeRef applied = CGDisplayCopyDisplayMode(id);
    const bool accepted = matches(applied);
    if (applied)
      CGDisplayModeRelease(applied);
    if (!accepted)
      CGDisplaySetDisplayMode(id, modes.current, nullptr);
    return accepted;
  }
  return false;
}

inline bool SameMacResolutionMode(CGDisplayModeRef mode,
                                  CGDisplayModeRef original) {
  return mode && original &&
         MacDisplayResolution(mode) == MacDisplayResolution(original) &&
         CGDisplayModeGetPixelWidth(mode) ==
             CGDisplayModeGetPixelWidth(original) &&
         CGDisplayModeGetPixelHeight(mode) ==
             CGDisplayModeGetPixelHeight(original) &&
         CGDisplayModeGetRefreshRate(mode) ==
             CGDisplayModeGetRefreshRate(original);
}

inline std::function<bool()>
CaptureMacDisplayResolution(const std::vector<DisplayInfo> &displays,
                            const DisplayResolutionChange &change) {
  if (change.display_id < 0 || change.display_id >= int(displays.size()))
    return {};
  const auto display = displays[change.display_id];
  CGDirectDisplayID id = 0;
  std::string key;
  if (!ResolveMacResolutionDisplay(display, id, key) ||
      key != change.display_key)
    return {};
  // Retain the exact mode, including Retina pixel density and refresh rate.
  std::shared_ptr<CGDisplayMode> original(CGDisplayCopyDisplayMode(id),
                                          [](CGDisplayModeRef mode) {
                                            if (mode)
                                              CGDisplayModeRelease(mode);
                                          });
  if (!original)
    return {};
  const bool headless = MacHeadlessDisplay::NameFor(id) != nullptr;
  const bool temporary = MacHeadlessDisplay::IsPrivacyDisplay(id) || MacHeadlessDisplay::IsExtension(id);
  return [display, key, original, headless, temporary] {
    CGDirectDisplayID id = 0;
    std::string current_key;
    if (!ResolveMacResolutionDisplay(display, id, current_key)) {
      // A retired virtual screen has no mode left to restore. Keep retrying
      // for physical panels, sleep, privacy isolation and uncertain topology.
      std::vector<CGDirectDisplayID> online;
      return (headless || temporary) && GetMacOnlineDisplays(online) &&
             std::find(online.begin(), online.end(), id) == online.end() &&
             std::none_of(online.begin(), online.end(), MacHeadlessDisplay::IsPrivacyDisplay);
    }
    if (current_key != key) return headless || temporary;
    CGDisplayModeRef current = CGDisplayCopyDisplayMode(id);
    const bool unchanged = SameMacResolutionMode(current, original.get());
    if (current)
      CGDisplayModeRelease(current);
    if (unchanged)
      return true;
    if (CGDisplaySetDisplayMode(id, original.get(), nullptr) != kCGErrorSuccess)
      return false;
    current = CGDisplayCopyDisplayMode(id);
    const bool restored = SameMacResolutionMode(current, original.get());
    if (current)
      CGDisplayModeRelease(current);
    return restored;
  };
}

} // namespace crossdesk

#endif
