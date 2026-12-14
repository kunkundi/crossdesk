/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-27
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _HEADLESS_DISPLAY_H_
#define _HEADLESS_DISPLAY_H_

#include <CoreGraphics/CGDirectDisplay.h>

#include <chrono>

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

// Caller owns the returned display until CFRelease.
CFTypeRef CreateMacPrivacyVirtualDisplay(CGDirectDisplayID& id);

}  // namespace crossdesk

#endif
