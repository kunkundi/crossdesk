/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-27
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _HEADLESS_DISPLAY_H_
#define _HEADLESS_DISPLAY_H_

#include <CoreGraphics/CGDirectDisplay.h>

#include <array>
#include <chrono>
#include <display_resolution.h>

namespace crossdesk {

// Owned by the desktop device manager. All operations run on its UI thread.
class MacHeadlessDisplay {
 public:
  MacHeadlessDisplay() = default;
  ~MacHeadlessDisplay();
  MacHeadlessDisplay(const MacHeadlessDisplay&) = delete;
  MacHeadlessDisplay& operator=(const MacHeadlessDisplay&) = delete;

  static const char* NameFor(CGDirectDisplayID id);
  static bool IsPrivacyDisplay(CGDirectDisplayID id);
  void Update(bool enabled, bool capturing, int frame_rate = 60);
  void Release();

 private:
  CFTypeRef display_ = nullptr;
  CGDirectDisplayID display_id_ = kCGNullDirectDisplay;
  std::chrono::steady_clock::time_point next_check_{};
  std::chrono::steady_clock::time_point release_after_{};
};

// Fixed-size local guard message. An empty table selects the standard
// privacy display. Custom sizes are points, not framebuffer pixels.
struct MacViewportConfig {
  std::array<DisplayResolution, 4> modes{};
  int scale = 0;
  int refresh = 60;
  CGDirectDisplayID source = 0;
  bool headless = false;
};

inline bool ValidMacViewport(DisplayResolution mode, int scale) {
  if ((scale != 1 && scale != 2) || !ValidVirtualFollowResolution(mode) ||
      mode.width < 480 || mode.height < 360) return false;
  const int w = mode.width * scale, h = mode.height * scale;
  return w <= 4096 && h <= 4096 && w <= 4 * h && h <= 4 * w &&
         int64_t(w) * h <= 3840 * 2160;
}

// Filter hints locally. Never mix orientations or duplicate a timing that
// WindowServer generates for the other density of a HiDPI display.
inline bool IncludeMacViewport(const MacViewportConfig& config, size_t index) {
  if (index >= config.modes.size()) return false;
  const auto mode = config.modes[index];
  const auto first = config.modes.front();
  if (!ValidMacViewport(mode, config.scale) ||
      (mode.width < mode.height) != (first.width < first.height)) return false;
  for (size_t i = 0; i < index; ++i) {
    const auto prior = config.modes[i];
    if (!ValidMacViewport(prior, config.scale)) continue;
    if (prior == mode || (config.scale == 2 &&
        (prior == DisplayResolution{mode.width * 2, mode.height * 2} ||
         mode == DisplayResolution{prior.width * 2, prior.height * 2}))) return false;
  }
  return true;
}

bool CanCreateMacVirtualDisplay();
bool SetMacViewportMode(CGDirectDisplayID id, DisplayResolution size, int scale);

// Caller owns the returned display until CFRelease.
CFTypeRef CreateMacPrivacyVirtualDisplay(CGDirectDisplayID& id, const MacViewportConfig& config);

}  // namespace crossdesk

#endif
