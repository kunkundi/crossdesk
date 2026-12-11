#ifndef CROSSDESK_UI_THEME_H_
#define CROSSDESK_UI_THEME_H_

#include "../../config_center/theme_preference.h"
#include "crossdesk_ui.h"

namespace crossdesk::ui_theme {

using ColorScheme = slint::cbindgen_private::ColorScheme;

template <typename Window>
void Apply(const slint::ComponentHandle<Window>& window, ThemePreference preference) {
  window->template global<ui::UiTheme>().set_color_scheme(
      preference == ThemePreference::dark ? ColorScheme::Dark :
      preference == ThemePreference::light ? ColorScheme::Light : ColorScheme::Unknown);
}

}  // namespace crossdesk::ui_theme

#endif
