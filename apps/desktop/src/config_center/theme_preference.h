#ifndef CROSSDESK_THEME_PREFERENCE_H_
#define CROSSDESK_THEME_PREFERENCE_H_

#include <array>
#include <string_view>

namespace crossdesk {

enum class ThemePreference { system, light, dark };

inline constexpr std::array<const char*, 3> kThemePreferenceNames{"system", "light", "dark"};

constexpr ThemePreference ParseThemePreference(std::string_view value) {
  if (value == "light") return ThemePreference::light;
  if (value == "dark") return ThemePreference::dark;
  return ThemePreference::system;
}

}  // namespace crossdesk

#endif
