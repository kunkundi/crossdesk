/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-07
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SLINT_BACKEND_H_
#define _SLINT_BACKEND_H_

#include <cstdint>
#include <string>
#include <string_view>

#include "config_center/slint_backend_preference.h"

namespace crossdesk {

struct SlintBackendSelection {
  bool success = true;
  std::string backend;
  std::string diagnostic;
};

inline constexpr char kSlintRendererProbeArgument[] = "--slint-renderer-probe";
inline constexpr uint32_t kSlintProbeFrameTimeoutMs = 2000;
inline constexpr int kSlintProbeNoFrame = 2;
inline constexpr int kSlintProbeSnapshotFailed = 3;
inline constexpr int kSlintProbeWindows10Radeon = 649;
inline constexpr int kSlintProbeWindows11Radeon780M = 1000;

// Call before creating any Slint components. The executable's main() must
// dispatch kSlintRendererProbeArgument before services, settings or the daemon.
SlintBackendSelection ConfigureWindowsSlintBackend(
    SlintBackendPreference preference = SlintBackendPreference::automatic,
    uint32_t probe_timeout_ms = 10000);

// Call on the UI thread when applying the resolved interface language.
void ConfigureWindowsSlintFontFallback(std::string_view locale);

// Internal child-process entry point; never call in the main application.
int RunSlintRendererProbe();

}  // namespace crossdesk

#endif
