/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-07
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SLINT_BACKEND_H_
#define _SLINT_BACKEND_H_

#include <cstdint>
#include <string>

namespace crossdesk {

struct SlintBackendSelection {
  bool success = true;
  std::string backend;
  std::string diagnostic;
};

inline constexpr char kSlintRendererProbeArgument[] = "--slint-renderer-probe";

// Call before creating any Sllint components. The executable's main() must
// dispatch kSlintRendererProbeArgument before services, settings or the daemon.
SlintBackendSelection ConfigureWindowsSlintBackend(
    uint32_t probe_timeout_ms = 10000);

// Ensure CJK glyphs are available for Chinese (and other CJK) UI text.
// When SLINT_FONT_PATH is unset, injects common Windows system font files
// (Microsoft YaHei / JhengHei, DengXian, SimSun, SimHei, etc.) so fontique
// can fall back instead of rendering tofu (口). Safe to call multiple times.
// Call before any Slint Window / component is created.
void EnsureWindowsCjkFontFallback();

// Internal child-process entry point; never call in the main application.
int RunSlintRendererProbe();

}  // namespace crossdesk

#endif
