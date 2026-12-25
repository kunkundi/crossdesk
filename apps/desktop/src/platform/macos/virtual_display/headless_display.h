/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-27
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _HEADLESS_DISPLAY_H_
#define _HEADLESS_DISPLAY_H_

#include <CoreGraphics/CGDirectDisplay.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <display_resolution.h>

namespace crossdesk {

struct MacViewportConfig;

// Owned by the desktop device manager. All operations run on its UI thread.
class MacHeadlessDisplay {
 public:
  MacHeadlessDisplay() = default;
  ~MacHeadlessDisplay();
  MacHeadlessDisplay(const MacHeadlessDisplay&) = delete;
  MacHeadlessDisplay& operator=(const MacHeadlessDisplay&) = delete;

  static const char* NameFor(CGDirectDisplayID id);
  static bool IsPrivacyDisplay(CGDirectDisplayID id);
  static bool IsExtension(CGDirectDisplayID id);
  void Update(bool enabled, bool capturing, int frame_rate = 60);
  bool CreateExtension();
  // Stage a new mode table before releasing the currently captured output.
  bool CreateReplacement(CGDirectDisplayID current, const MacViewportConfig& config);
  void Swap(MacHeadlessDisplay& other);
  CGDirectDisplayID ExtensionId() const;
  void Release();

 private:
  CFTypeRef display_ = nullptr;
  CGDirectDisplayID display_id_ = kCGNullDirectDisplay;
  std::chrono::steady_clock::time_point next_check_{};
  std::chrono::steady_clock::time_point release_after_{};
};

inline constexpr int kMaxMacViewportPixels = 3840 * 2160;

inline bool ValidMacViewport(DisplayResolution mode, int scale) {
  if ((scale != 1 && scale != 2) || !ValidVirtualFollowResolution(mode) ||
      mode.width < 480 || mode.height < 360) return false;
  const int w = mode.width * scale, h = mode.height * scale;
  return w <= 4096 && h <= 4096 && w <= 4 * h && h <= 4 * w &&
         int64_t(w) * h <= kMaxMacViewportPixels;
}

// Keep the last confirmed virtual size for an immediate return, then three
// older sizes as on Windows. Only the current follow transaction inherits it.
struct MacViewportHistory {
  static constexpr size_t kCapacity = 1 + 3;
  std::array<DisplayResolution, kCapacity> modes{};

  void Remember(DisplayResolution mode) {
    if (!ValidMacViewport(mode, 1)) return;
    auto pos = std::find(modes.begin(), modes.end(), mode);
    if (pos == modes.end()) pos = modes.end() - 1;
    std::move_backward(modes.begin(), pos, pos + 1);
    modes.front() = mode;
  }
};

// Fixed-size local guard message. A zero scale selects the standard
// privacy display. Custom sizes are points, not framebuffer pixels.
struct MacViewportConfig {
  DisplayResolution requested{};
  std::array<DisplayResolution, 2> hints{};
  MacViewportHistory history;
  int scale = 0;
  int refresh = 60;
  CGDirectDisplayID source = 0;
  bool headless = false;
};

bool CanCreateMacVirtualDisplay();
bool SetMacViewportMode(CGDirectDisplayID id, DisplayResolution size, int scale);

// Caller owns the returned display until CFRelease.
CFTypeRef CreateMacPrivacyVirtualDisplay(CGDirectDisplayID& id, const MacViewportConfig& config);

}  // namespace crossdesk

#endif
