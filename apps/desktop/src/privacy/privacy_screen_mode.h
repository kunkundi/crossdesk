/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-03
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PRIVACY_SCREEN_MODE_H_
#define _PRIVACY_SCREEN_MODE_H_

namespace crossdesk {

enum class PrivacyScreenMode { cover, black, display_off };

// The first available mode is the platform default.
inline constexpr PrivacyScreenMode kPrivacyScreenModes[] = {
#if defined(_WIN32) || defined(__APPLE__)
    PrivacyScreenMode::cover,
#endif
    PrivacyScreenMode::black,
    PrivacyScreenMode::display_off,
};

}  // namespace crossdesk

#endif
