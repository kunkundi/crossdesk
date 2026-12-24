/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-03
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PRIVACY_SCREEN_MODE_H_
#define _PRIVACY_SCREEN_MODE_H_

namespace crossdesk {

enum class PrivacyScreenMode { cover, black, display_off };

#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
// Display order in settings. Unavailable modes can still appear in older profiles.
inline constexpr PrivacyScreenMode kPrivacyScreenModes[] = {
#if defined(_WIN32) || defined(__APPLE__)
    PrivacyScreenMode::cover,
#endif
    PrivacyScreenMode::black,
    PrivacyScreenMode::display_off,
};

constexpr bool IsPrivacyScreenModeSupported(PrivacyScreenMode mode) {
#if defined(_WIN32) && !defined(_WIN64)
  return mode == PrivacyScreenMode::display_off;
#else
#ifdef __APPLE__
  if (mode == PrivacyScreenMode::display_off) {
    if (__builtin_available(macOS 14.0, *)) return true;
    return false;
  }
#endif
  for (auto supported : kPrivacyScreenModes)
    if (mode == supported) return true;
  return false;
#endif
}

inline constexpr auto kDefaultPrivacyScreenMode =
    IsPrivacyScreenModeSupported(kPrivacyScreenModes[0])
        ? kPrivacyScreenModes[0] : PrivacyScreenMode::display_off;
#endif

}  // namespace crossdesk

#endif
