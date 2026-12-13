/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-10
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _UI_THEME_H_
#define _UI_THEME_H_

#include "../../config_center/theme_preference.h"
#include "crossdesk_ui.h"

namespace crossdesk::ui_theme {

using ColorScheme = slint::language::ColorScheme;

template <typename Window>
void Apply(const slint::ComponentHandle<Window>& window, ThemePreference preference) {
  window->template global<ui::UiTheme>().set_color_scheme(
      preference == ThemePreference::dark ? ColorScheme::Dark :
      preference == ThemePreference::light ? ColorScheme::Light : ColorScheme::Unknown);
}

}  // namespace crossdesk::ui_theme

#endif
