#include "stream_titlebar.h"

#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>

#include <memory>
#include <optional>

#include "crossdesk_ui.h"

namespace crossdesk {
namespace {
constexpr wchar_t kDwm[] = L"Software\\Microsoft\\Windows\\DWM";
constexpr wchar_t kPersonalize[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
constexpr UINT_PTR kThemeSubclassId = 1;
using WeakStream = slint::ComponentWeakHandle<ui::StreamWindow>;

std::optional<DWORD> ReadSetting(const wchar_t* key, const wchar_t* name) {
  DWORD value = 0;
  DWORD size = sizeof(value);
  if (RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr,
                   &value, &size) != ERROR_SUCCESS) return std::nullopt;
  return value;
}

slint::Color ToColor(COLORREF color) {
  return slint::Color::from_rgb_uint8(GetRValue(color), GetGValue(color), GetBValue(color));
}

COLORREF CaptionText(COLORREF background) {
  // Windows uses this weighted brightness to choose text on an accent color.
  const int brightness = 2 * GetRValue(background) + 5 * GetGValue(background) +
                         GetBValue(background);
  return brightness > 8 * 128 ? RGB(0, 0, 0) : RGB(255, 255, 255);
}

void ApplyTitlebarTheme(const ui::StreamWindow& stream) {
  const auto& theme = stream.global<ui::WindowsTitlebarTheme>();
  HIGHCONTRASTW contrast{sizeof(contrast)};
  const bool high_contrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast),
      &contrast, 0) && (contrast.dwFlags & HCF_HIGHCONTRASTON);
  theme.set_high_contrast(high_contrast);
  if (high_contrast) {
    theme.set_active_background(ToColor(GetSysColor(COLOR_ACTIVECAPTION)));
    theme.set_active_text(ToColor(GetSysColor(COLOR_CAPTIONTEXT)));
    theme.set_inactive_background(ToColor(GetSysColor(COLOR_INACTIVECAPTION)));
    theme.set_inactive_text(ToColor(GetSysColor(COLOR_INACTIVECAPTIONTEXT)));
    theme.set_highlight(ToColor(GetSysColor(COLOR_HIGHLIGHT)));
    theme.set_highlight_text(ToColor(GetSysColor(COLOR_HIGHLIGHTTEXT)));
    return;
  }

  const bool dark = ReadSetting(kPersonalize, L"AppsUseLightTheme").value_or(1) == 0;
  const COLORREF neutral = dark ? RGB(32, 32, 32) : RGB(255, 255, 255);
  const auto accent = ReadSetting(kDwm, L"AccentColor");
  const bool color_caption = ReadSetting(kDwm, L"ColorPrevalence").value_or(0) != 0;
  const auto inactive_accent = color_caption ? ReadSetting(kDwm, L"AccentColorInactive")
                                             : std::nullopt;
  const COLORREF active = color_caption ? accent.value_or(neutral) : neutral;
  const COLORREF muted_text = dark ? RGB(170, 170, 170) : RGB(102, 102, 102);
  const COLORREF highlight = accent.value_or(GetSysColor(COLOR_HIGHLIGHT));
  theme.set_active_background(ToColor(active));
  theme.set_active_text(ToColor(CaptionText(active)));
  theme.set_inactive_background(ToColor(inactive_accent.value_or(neutral)));
  theme.set_inactive_text(ToColor(inactive_accent ? CaptionText(*inactive_accent) : muted_text));
  theme.set_highlight(ToColor(highlight));
  theme.set_highlight_text(ToColor(CaptionText(highlight)));
}

LRESULT CALLBACK TitlebarProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                              UINT_PTR id, DWORD_PTR data) {
  auto* weak = reinterpret_cast<WeakStream*>(data);
  switch (message) {
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
    case WM_SYSCOLORCHANGE:
    case WM_DWMCOLORIZATIONCOLORCHANGED:
      if (auto stream = weak->lock()) ApplyTitlebarTheme(**stream);
      break;
    case WM_NCDESTROY:
      RemoveWindowSubclass(window, TitlebarProc, id);
      delete weak;
      break;
  }
  return DefSubclassProc(window, message, wparam, lparam);
}
}  // namespace

bool ConfigureWindowsStreamTitlebar(const slint::ComponentHandle<ui::StreamWindow>& stream) {
  const auto window = stream->window().win32_hwnd();
  if (!window) return false;
  const auto style = GetWindowLongPtrW(window, GWL_STYLE);
  if (!(style & WS_THICKFRAME)) return false;
  DWORD_PTR data = 0;
  if (!GetWindowSubclass(window, TitlebarProc, kThemeSubclassId, &data)) {
    auto weak = std::make_unique<WeakStream>(stream);
    if (!SetWindowSubclass(window, TitlebarProc, kThemeSubclassId,
                           reinterpret_cast<DWORD_PTR>(weak.get()))) return false;
    weak.release();
    ApplyTitlebarTheme(*stream);
  }

  // Let the tabs occupy the caption while retaining the native resize frame.
  // Winit's undecorated OpenGL window can disagree with Win32 hit coordinates.
  if (!(style & WS_CAPTION)) return true;
  if (!SetWindowLongPtrW(window, GWL_STYLE, style & ~WS_CAPTION)) return false;
  constexpr UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                         SWP_NOACTIVATE | SWP_FRAMECHANGED;
  if (SetWindowPos(window, nullptr, 0, 0, 0, 0, flags)) return true;
  SetWindowLongPtrW(window, GWL_STYLE, style);
  SetWindowPos(window, nullptr, 0, 0, 0, 0, flags);
  return false;
}
}  // namespace crossdesk
