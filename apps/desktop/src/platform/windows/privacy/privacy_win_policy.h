/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-08
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PRIVACY_WIN_POLICY_H_
#define _PRIVACY_WIN_POLICY_H_

#include <cstdint>

namespace crossdesk {

enum class PrivacyCoverMode { none, high_band, standard_topmost };

inline constexpr uint32_t kPrivacyHighBand = 18;

// Windows DWM assigns bands monotonically (ZBID_ABOVELOCK_UX = 18 sits above
// ordinary desktop, taskbar, IME, UIAccess and shell bands 0..17). Only bands
// at or above the active cover band can render above a high-band cover.
inline bool ShouldIgnoreOverlapBand(uint32_t cover_band, uint32_t above_band) {
  if (cover_band == kPrivacyHighBand) {
    return above_band < cover_band;
  }
  return above_band == 0 || above_band == 1;
}

// SHQueryUserNotificationState can fail transiently during desktop switches,
// shell restarts, or lock-screen transitions. Only treat an explicit report of
// QUNS_RUNNING_D3D_FULL_SCREEN as exclusive fullscreen blocking coverage.
inline bool IsExclusiveD3dFullscreen(bool query_succeeded,
                                     int notification_state,
                                     int d3d_fullscreen_value) {
  return query_succeeded && notification_state == d3d_fullscreen_value;
}

// Ctrl+Alt+Shift+F12 RegisterHotKey fails if another app already bound that
// global shortcut. When block_input is true, PrivacyInputGuard::KeyboardHook
// detects the physical chord directly; when local unlock is disabled, the
// hotkey is unused. In both cases RegisterHotKey failure is non-fatal.
inline bool IsHotkeyRegistrationFatal(bool block_input,
                                      bool allow_local_unlock) {
  return !block_input && allow_local_unlock;
}

}  // namespace crossdesk

#endif  // _PRIVACY_WIN_POLICY_H_
