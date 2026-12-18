#include "stream_titlebar.h"

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>

#include <cmath>
#include <memory>
#include <optional>
#include <utility>

#include "ui/ui_theme.h"

namespace crossdesk {
namespace {
constexpr wchar_t kPersonalize[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
constexpr UINT_PTR kTitlebarSubclassId = 1;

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

bool HighContrastEnabled() {
  HIGHCONTRASTW contrast{sizeof(contrast)};
  return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast),
      &contrast, 0) && (contrast.dwFlags & HCF_HIGHCONTRASTON);
}

bool ApplyCaptionAppearance(HWND window, ui_theme::ColorScheme scheme, bool high_contrast) {
  const BOOL dark = !high_contrast && (scheme == ui_theme::ColorScheme::Dark ||
      (scheme == ui_theme::ColorScheme::Unknown && ReadSetting(kPersonalize, L"AppsUseLightTheme").value_or(1) == 0));
  DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
  return dark;
}

// Winit can restore the system appearance when Windows broadcasts a theme
// change. Reapply a manual choice after the native window handles the message.
LRESULT CALLBACK NativeCaptionProc(HWND window, UINT message, WPARAM wparam,
                                   LPARAM lparam, UINT_PTR id, DWORD_PTR) {
  if (message == WM_NCDESTROY) RemoveWindowSubclass(window, NativeCaptionProc, id);
  const auto result = DefSubclassProc(window, message, wparam, lparam);
  if (message == WM_SETTINGCHANGE || message == WM_THEMECHANGED || message == WM_SYSCOLORCHANGE) {
    DWORD_PTR data = 0;
    if (GetWindowSubclass(window, NativeCaptionProc, id, &data))
      ApplyCaptionAppearance(window, static_cast<ui_theme::ColorScheme>(data), HighContrastEnabled());
  }
  return result;
}

void ApplyTitlebarTheme(HWND window, const auto& stream, bool multiple_displays) {
  const auto& theme = stream.template global<ui::WindowsTitlebarTheme>();
  const bool high_contrast = HighContrastEnabled();
  theme.set_high_contrast(high_contrast);
  const auto scheme = stream.template global<ui::UiTheme>().get_color_scheme();
  const bool dark = ApplyCaptionAppearance(window, scheme, high_contrast);
  const COLORREF background = multiple_displays
      ? (dark ? RGB(29, 31, 36) : RGB(237, 240, 245))
      : (dark ? RGB(35, 36, 39) : RGB(255, 255, 255));
  if (high_contrast) {
    theme.set_active_background(ToColor(GetSysColor(COLOR_ACTIVECAPTION)));
    theme.set_active_text(ToColor(GetSysColor(COLOR_CAPTIONTEXT)));
    theme.set_inactive_background(ToColor(GetSysColor(COLOR_INACTIVECAPTION)));
    theme.set_inactive_text(ToColor(GetSysColor(COLOR_INACTIVECAPTIONTEXT)));
    theme.set_highlight(ToColor(GetSysColor(COLOR_HIGHLIGHT)));
    theme.set_highlight_text(ToColor(GetSysColor(COLOR_HIGHLIGHTTEXT)));
    return;
  }
  const COLORREF text = multiple_displays
      ? (dark ? RGB(193, 198, 208) : RGB(72, 81, 95))
      : (dark ? RGB(236, 237, 239) : RGB(0, 0, 0));
  theme.set_active_background(ToColor(background));
  theme.set_inactive_background(ToColor(background));
  theme.set_active_text(ToColor(text));
  theme.set_inactive_text(ToColor(dark ? RGB(178, 181, 189) : RGB(102, 102, 102)));
}

template <typename Window>
struct Titlebar {
  slint::ComponentWeakHandle<Window> stream;
  WindowsStreamMove move = WindowsStreamMove::Idle;
  bool resizing = false;
  bool changing_dpi = false;
  int height = 0;
  UINT dpi = 0;
  DWORD frame_style = 0;
  std::optional<ui_theme::ColorScheme> color_scheme;
  bool multiple_displays = false;
};

WindowsStreamMove NativeMoveState(HWND window) {
  GUITHREADINFO info{sizeof(info)};
  if (GetGUIThreadInfo(GetCurrentThreadId(), &info) && info.hwndMoveSize == window)
    return WindowsStreamMove::Active;
  return WindowsStreamMove::Idle;
}

bool SetCaptionFrame(HWND window) {
  // Keep the native sizing frame and let Slint paint the full caption. DWM
  // can report valid button bounds while leaving the OpenGL surface blank.
  const DWORD style = GetWindowLongW(window, GWL_STYLE) & ~WS_CAPTION;
  const DWORD ex_style = GetWindowLongW(window, GWL_EXSTYLE);
  RECT bounds{};
  UINT flags = SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED;
  if (IsZoomed(window) || IsIconic(window)) {
    flags |= SWP_NOSIZE;
  } else if (!GetClientRect(window, &bounds) ||
             !AdjustWindowRectExForDpi(&bounds, style, FALSE, ex_style, GetDpiForWindow(window))) {
    return false;
  } else {
    bounds.top = 0;  // WM_NCCALCSIZE extends the client through the top sizing border.
  }
  SetLastError(ERROR_SUCCESS);
  if (!SetWindowLongW(window, GWL_STYLE, style) && GetLastError()) return false;
  return SetWindowPos(window, nullptr, 0, 0, bounds.right - bounds.left,
                      bounds.bottom - bounds.top, flags);
}

// Without WS_CAPTION, Windows maximizes over the taskbar. Size the outer
// frame around the work area, including when winit restores it from fullscreen.
void FitMaximizedFrame(HWND window, DWORD style, WINDOWPOS& pos) {
  if (pos.flags & SWP_NOSIZE) return;
  const RECT proposed{pos.x, pos.y, pos.x + pos.cx, pos.y + pos.cy};
  const auto monitor = pos.flags & SWP_NOMOVE
      ? MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)
      : MonitorFromRect(&proposed, MONITOR_DEFAULTTONEAREST);
  MONITORINFO info{sizeof(info)};
  if (!GetMonitorInfoW(monitor, &info)) return;
  RECT bounds = info.rcWork;
  if (!AdjustWindowRectExForDpi(&bounds, style, FALSE, GetWindowLongW(window, GWL_EXSTYLE),
                                GetDpiForWindow(window))) return;
  pos.flags &= ~SWP_NOMOVE;
  pos.x = bounds.left;
  pos.y = bounds.top;
  pos.cx = bounds.right - bounds.left;
  pos.cy = bounds.bottom - bounds.top;
}

bool UpdateFrame(HWND window, const auto& stream, auto& bar) {
  if (IsIconic(window)) return true;
  const DWORD style = GetWindowLongW(window, GWL_STYLE);
  const DWORD frame_style = style & (WS_THICKFRAME | WS_MAXIMIZE);
  const UINT dpi = GetDpiForWindow(window);
  if (dpi == bar.dpi && frame_style == bar.frame_style) return true;
  RECT frame{};
  // Use the standard caption height even though Slint draws the titlebar.
  if ((style & WS_THICKFRAME) &&
      !AdjustWindowRectExForDpi(&frame, style | WS_CAPTION, FALSE,
                                GetWindowLongW(window, GWL_EXSTYLE), dpi))
    return false;
  // The client starts at the window top when restored and at the work area
  // when maximized. Match the corresponding standard caption in pixels.
  const int height = -frame.top + (IsZoomed(window) ? frame.left : 0);
  bar.height = height;
  bar.dpi = dpi;
  bar.frame_style = frame_style;
  const float scale = stream.window().scale_factor();
  stream.set_windows_caption_height(height / scale);
  return true;
}

LRESULT HitTest(HWND window, const auto& stream, const auto& bar, LPARAM lparam) {
  POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
  RECT client{};
  if (!ScreenToClient(window, &point) || !GetClientRect(window, &client) ||
      !PtInRect(&client, point)) return HTNOWHERE;

  const float scale = stream.window().scale_factor();
  if (!IsZoomed(window)) {
    const int padding = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, bar.dpi);
    const int x = GetSystemMetricsForDpi(SM_CXSIZEFRAME, bar.dpi) + padding;
    const int y = GetSystemMetricsForDpi(SM_CYSIZEFRAME, bar.dpi) + padding;
    const bool left = point.x < x, right = point.x >= client.right - x;
    if (point.y < y) return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
  }
  if (point.y < bar.height &&
      point.x >= std::ceil(stream.get_windows_tabs_width() * scale) &&
      point.x < client.right - std::ceil(stream.get_windows_buttons_width() * scale)) return HTCAPTION;
  return HTCLIENT;
}

template <typename Window>
LRESULT CALLBACK TitlebarProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                             UINT_PTR id, DWORD_PTR data) {
  auto* bar = reinterpret_cast<Titlebar<Window>*>(data);
  if (message == WM_NCDESTROY) {
    RemoveWindowSubclass(window, TitlebarProc<Window>, id);
    delete bar;
    return DefSubclassProc(window, message, wparam, lparam);
  }
  const DWORD style = GetWindowLongW(window, GWL_STYLE);
  if (message == WM_STYLECHANGING && static_cast<int>(wparam) == GWL_STYLE) {
    // Winit restores the overlapped window style on exit from fullscreen.
    reinterpret_cast<STYLESTRUCT*>(lparam)->styleNew &= ~WS_CAPTION;
  }
  const bool framed = (style & WS_THICKFRAME) != 0;
  if (message == WM_DPICHANGED && framed && !IsZoomed(window) && !IsIconic(window)) {
    // Winit synchronously moves and resizes the frame inside WM_DPICHANGED.
    const bool previous = std::exchange(bar->changing_dpi, true);
    const auto result = DefSubclassProc(window, message, wparam, lparam);
    DWORD_PTR current = 0;
    if (GetWindowSubclass(window, TitlebarProc<Window>, id, &current) && current == data)
      bar->changing_dpi = previous;
    return result;
  }
  if (framed && message == WM_NCHITTEST && bar->height > 0) {
    if (auto stream = bar->stream.lock()) {
      const auto hit = HitTest(window, **stream, *bar, lparam);
      if (hit != HTNOWHERE) return hit;
    }
    // The outer resize border belongs to Windows, including beside Close.
    return DefSubclassProc(window, message, wparam, lparam);
  }
  if (framed) {
    if (message == WM_WINDOWPOSCHANGING && !IsIconic(window)) {
      auto& pos = *reinterpret_cast<WINDOWPOS*>(lparam);
      if (IsZoomed(window)) {
        const auto result = DefSubclassProc(window, message, wparam, lparam);
        FitMaximizedFrame(window, style, pos);
        return result;
      }
      // Winit includes both sizing borders in its async client-size requests
      // and DPI moves. Our client extends through the top one (WM_NCCALCSIZE).
      constexpr UINT async_resize = SWP_ASYNCWINDOWPOS | SWP_NOMOVE;
      const bool dpi_move = bar->changing_dpi && !(pos.flags & SWP_NOMOVE);
      RECT frame{};
      if (!(pos.flags & SWP_NOSIZE) && (dpi_move || (pos.flags & async_resize) == async_resize) &&
          AdjustWindowRectExForDpi(&frame, style, FALSE, GetWindowLongW(window, GWL_EXSTYLE),
                                   GetDpiForWindow(window)))
        pos.cy += frame.top;
    }
    if (message == WM_NCCALCSIZE && wparam && !IsIconic(window)) {
      auto& client = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam)->rgrc[0];
      if (!IsZoomed(window)) {
        // Without WS_CAPTION Windows still paints a strip above the client.
        // Let Slint fill it and keep the other three native sizing borders.
        const LONG top = client.top;
        const auto result = DefSubclassProc(window, message, wparam, lparam);
        client.top = top;
        return result;
      }
      // On fullscreen exit winit asks for the client before resizing the frame.
      MONITORINFO info{sizeof(info)};
      if (GetMonitorInfoW(MonitorFromRect(&client, MONITOR_DEFAULTTONEAREST), &info)) {
        client = info.rcWork;
        return 0;
      }
    }
  } else if (message == WM_NCCALCSIZE && wparam && IsZoomed(window)) {
    // Winit removes the frame for fullscreen but retains the maximized state.
    // Keep the proposed client rect so it also covers the taskbar.
    return 0;
  }
  switch (message) {
    case WM_ENTERSIZEMOVE:
      bar->move = WindowsStreamMove::Active;
      bar->resizing = false;
      // Apply the swap interval with this window's GL context current, even
      // when a static desktop isn't scheduling video frames.
      RedrawWindow(window, nullptr, nullptr, RDW_INTERNALPAINT);
      break;
    case WM_SIZING:
      bar->resizing = true;
      break;
    case WM_EXITSIZEMOVE:
      // Defer placement to the UI tick, after Windows has settled the frame and DPI.
      bar->move = bar->resizing ? WindowsStreamMove::Resized : WindowsStreamMove::Moved;
      RedrawWindow(window, nullptr, nullptr, RDW_INTERNALPAINT);
      break;
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
    case WM_SYSCOLORCHANGE:
    case WM_DWMCOLORIZATIONCOLORCHANGED:
    case WM_DWMCOMPOSITIONCHANGED:
      if (auto stream = bar->stream.lock()) {
        ApplyTitlebarTheme(window, **stream, bar->multiple_displays);
        bar->frame_style = ~DWORD{0};
      }
      break;
  }
  return DefSubclassProc(window, message, wparam, lparam);
}

template <typename Window>
void ResetCaptionFrame(HWND window) {
  DWORD_PTR data = 0;
  if (!GetWindowSubclass(window, TitlebarProc<Window>, kTitlebarSubclassId, &data) ||
      !RemoveWindowSubclass(window, TitlebarProc<Window>, kTitlebarSubclassId)) return;
  std::unique_ptr<Titlebar<Window>> bar(reinterpret_cast<Titlebar<Window>*>(data));
  SetWindowLongW(window, GWL_STYLE, GetWindowLongW(window, GWL_STYLE) | WS_CAPTION);
  SetWindowPos(window, nullptr, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

}  // namespace

template <typename Window>
WindowsStreamMove PollWindowsStreamMove(const slint::ComponentHandle<Window>& stream,
                                        bool consume_finished) {
  const HWND window = stream->window().win32_hwnd();
  if (!window) return WindowsStreamMove::Idle;
  DWORD_PTR data = 0;
  if (!GetWindowSubclass(window, TitlebarProc<Window>, kTitlebarSubclassId, &data))
    return NativeMoveState(window);
  auto& move = reinterpret_cast<Titlebar<Window>*>(data)->move;
  if (!consume_finished || move == WindowsStreamMove::Active) return move;
  return std::exchange(move, WindowsStreamMove::Idle);
}
template WindowsStreamMove PollWindowsStreamMove(const slint::ComponentHandle<ui::StreamWindow>&, bool);
template WindowsStreamMove PollWindowsStreamMove(const slint::ComponentHandle<ui::DisplayWindow>&, bool);

template <typename Window>
void InitializeWindowsStreamTitlebar(const slint::ComponentHandle<Window>& stream) {
  stream->set_windows_titlebar(true);
}
template void InitializeWindowsStreamTitlebar(const slint::ComponentHandle<ui::StreamWindow>&);
template void InitializeWindowsStreamTitlebar(const slint::ComponentHandle<ui::DisplayWindow>&);

template <typename Window>
void ConfigureWindowsNativeTitlebar(const slint::ComponentHandle<Window>& component) {
  const HWND window = component->window().win32_hwnd();
  if (!window) return;
  const auto scheme = component->template global<ui::UiTheme>().get_color_scheme();
  DWORD_PTR previous = 0;
  const bool installed = GetWindowSubclass(window, NativeCaptionProc, kTitlebarSubclassId, &previous);
  if (scheme == ui_theme::ColorScheme::Unknown) {
    if (!installed) return;
    RemoveWindowSubclass(window, NativeCaptionProc, kTitlebarSubclassId);
  } else {
    const auto data = static_cast<DWORD_PTR>(scheme);
    if (installed && previous == data) return;
    SetWindowSubclass(window, NativeCaptionProc, kTitlebarSubclassId, data);
  }
  ApplyCaptionAppearance(window, scheme, HighContrastEnabled());
}

template void ConfigureWindowsNativeTitlebar(const slint::ComponentHandle<ui::MainWindow>&);
template void ConfigureWindowsNativeTitlebar(const slint::ComponentHandle<ui::FileBrowserWindow>&);
template void ConfigureWindowsNativeTitlebar(const slint::ComponentHandle<ui::StreamWindow>&);
template void ConfigureWindowsNativeTitlebar(const slint::ComponentHandle<ui::DisplayWindow>&);

template <typename Window>
bool ConfigureWindowsStreamTitlebar(const slint::ComponentHandle<Window>& stream) {
  const HWND window = stream->window().win32_hwnd();
  if (!window) return false;
  DWORD_PTR data = 0;
  if (!GetWindowSubclass(window, TitlebarProc<Window>, kTitlebarSubclassId, &data)) {
    if (IsIconic(window) || (GetWindowLongW(window, GWL_STYLE) & WS_CAPTION) != WS_CAPTION)
      return true;
    auto bar = std::make_unique<Titlebar<Window>>(slint::ComponentWeakHandle(stream));
    bar->move = NativeMoveState(window);
    data = reinterpret_cast<DWORD_PTR>(bar.get());
    if (!SetWindowSubclass(window, TitlebarProc<Window>, kTitlebarSubclassId, data)) return false;
    bar.release();  // The subclass owns its state until WM_NCDESTROY.
    if (!SetCaptionFrame(window)) {
      ResetCaptionFrame<Window>(window);
      return false;
    }
  }
  auto* bar = reinterpret_cast<Titlebar<Window>*>(data);
  const auto scheme = stream->template global<ui::UiTheme>().get_color_scheme();
  bool multiple_displays = false;
  if constexpr (requires { stream->get_displays(); }) {
    const auto displays = stream->get_displays();
    multiple_displays = displays && displays->row_count() > 1;
  }
  if (bar->color_scheme != scheme || bar->multiple_displays != multiple_displays) {
    bar->color_scheme = scheme;
    bar->multiple_displays = multiple_displays;
    ApplyTitlebarTheme(window, *stream, multiple_displays);
  }
  if (UpdateFrame(window, *stream, *bar)) return true;
  ResetCaptionFrame<Window>(window);
  return false;
}
template bool ConfigureWindowsStreamTitlebar(const slint::ComponentHandle<ui::StreamWindow>&);
template bool ConfigureWindowsStreamTitlebar(const slint::ComponentHandle<ui::DisplayWindow>&);

}  // namespace crossdesk
