/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-10
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _THEME_PREFERENCE_H_
#define _THEME_PREFERENCE_H_

#include <array>
#include <string_view>

namespace crossdesk {

enum class ThemePreference { system, light, dark };

inline constexpr std::array<const char*, 3> kThemePreferenceNames{
    "system", "light", "dark"};

constexpr ThemePreference ParseThemePreference(std::string_view value) {
  if (value == "light") return ThemePreference::light;
  if (value == "dark") return ThemePreference::dark;
  return ThemePreference::system;
}

}  // namespace crossdesk

#endif
