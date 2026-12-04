/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SLINT_BACKEND_PREFERENCE_H_
#define _SLINT_BACKEND_PREFERENCE_H_

#include <array>

namespace crossdesk {

enum class SlintBackendPreference { automatic, gpu, software };

// Settings display these in enum order and persist the backend name.
inline constexpr std::array<const char*, 3> kSlintBackendNames{
    "auto",
#if defined(__APPLE__)
    "winit-skia",
#else
    "winit-femtovg",
#endif
    "winit-software"};

constexpr const char* SlintBackendName(SlintBackendPreference preference) {
  return kSlintBackendNames[static_cast<unsigned>(preference)];
}

}  // namespace crossdesk

#endif
