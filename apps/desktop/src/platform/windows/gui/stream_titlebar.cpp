#include "stream_titlebar.h"

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <winternl.h>

#include <cmath>
#include <memory>
#include <optional>

#include "ui/ui_theme.h"

namespace crossdesk {
namespace {
constexpr wchar_t kPersonalize[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
constexpr UINT_PTR kTitlebarSubclassId = 1;
// A native non-client edge makes DWM end the caption buttons at the visible
// border. Winit includes this extended frame style when sizing a no-frame window.
constexpr DWORD kCaptionEdge = WS_EX_DLGMODALFRAME;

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
  // Extend the display tab surface under the system buttons without letting
  // the Windows accent override it. High contrast uses system colors throughout.
  const COLORREF background = multiple_displays
      ? (dark ? RGB(29, 31, 36) : RGB(237, 240, 245))
      : (dark ? RGB(35, 36, 39) : RGB(255, 255, 255));
  if (theme.get_native_buttons()) {
    const COLORREF color = high_contrast ? DWMWA_COLOR_DEFAULT : background;
    DwmSetWindowAttribute(window, DWMWA_CAPTION_COLOR, &color, sizeof(color));
  }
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
  bool native_buttons;
  bool added_edge;
  int height = 0;
  UINT dpi = 0;
  DWORD frame_style = 0;
  std::optional<ui_theme::ColorScheme> color_scheme;
  bool multiple_displays = false;
};

bool AdjustForCaptionEdge(HWND window, RECT& bounds) {
  return AdjustWindowRectExForDpi(&bounds, 0, FALSE, kCaptionEdge, GetDpiForWindow(window));
}

bool SetCaptionFrame(HWND window, bool native_buttons) {
  const DWORD style = GetWindowLongW(window, GWL_STYLE) & ~WS_CAPTION;
  const DWORD ex_style = GetWindowLongW(window, GWL_EXSTYLE);
  RECT bounds{};
  UINT flags = SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED;
  if (IsZoomed(window) || IsIconic(window)) {
    flags |= SWP_NOSIZE;
  } else if (!GetClientRect(window, &bounds) ||
             !AdjustWindowRectExForDpi(&bounds, native_buttons ? 0 : style, FALSE,
                                       native_buttons ? kCaptionEdge : ex_style, GetDpiForWindow(window))) {
    return false;
  } else if (!native_buttons) {
    bounds.top = 0;  // WM_NCCALCSIZE extends the client through the top sizing border.
  }
  SetLastError(ERROR_SUCCESS);
  if (!SetWindowLongW(window, native_buttons ? GWL_EXSTYLE : GWL_STYLE,
                      native_buttons ? ex_style | kCaptionEdge : style) && GetLastError()) return false;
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

bool HasFrame(DWORD style, bool native_buttons) {
  return native_buttons ? (style & WS_CAPTION) == WS_CAPTION : (style & WS_THICKFRAME) != 0;
}

bool UpdateFrame(HWND window, const auto& stream, auto& bar) {
  if (IsIconic(window)) return true;
  const DWORD style = GetWindowLongW(window, GWL_STYLE);
  // DWM reports provisional button bounds for a hidden HWND. Re-measure
  // after the first show, when the buttons use the monitor's actual DPI.
  const DWORD frame_style = style & (WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZE | WS_VISIBLE);
  const UINT dpi = GetDpiForWindow(window);
  if (dpi == bar.dpi && frame_style == bar.frame_style) return true;
  RECT frame{};
  // Measure the same decorated window even when Slint draws the buttons and
  // WS_CAPTION has been removed from the actual HWND.
  if (HasFrame(style, bar.native_buttons) &&
      !AdjustWindowRectExForDpi(&frame, style | WS_CAPTION, FALSE,
                                GetWindowLongW(window, GWL_EXSTYLE) & ~kCaptionEdge, dpi))
    return false;
  // The client starts at the window top when restored and at the work area
  // when maximized. Match the corresponding standard caption in pixels.
  const int height = -frame.top + (IsZoomed(window) ? frame.left : 0);
  if (bar.native_buttons) {
    MARGINS margins{0, 0, height, 0};
    if (FAILED(DwmExtendFrameIntoClientArea(window, &margins))) return false;
  }
  bar.height = height;
  bar.dpi = dpi;
  bar.frame_style = frame_style;
  const float scale = stream.window().scale_factor();
  stream.set_windows_caption_height(height / scale);
  if (!bar.native_buttons) return true;
  RECT buttons{}, outer{}, client{};
  POINT origin{};
  if (height && (style & WS_VISIBLE) &&
      SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CAPTION_BUTTON_BOUNDS, &buttons, sizeof(buttons))) &&
      buttons.right > buttons.left && GetWindowRect(window, &outer) &&
      GetClientRect(window, &client) && ClientToScreen(window, &origin)) {
    stream.set_windows_buttons_width((origin.x + client.right - outer.left - buttons.left) / scale);
  }
  return true;
}

LRESULT HitTest(HWND window, const auto& stream, const auto& bar,
                WPARAM wparam, LPARAM lparam) {
  const POINT screen{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
  POINT point = screen;
  RECT client{};
  if (!ScreenToClient(window, &point) || !GetClientRect(window, &client) ||
      !PtInRect(&client, point)) return HTNOWHERE;

  const float scale = stream.window().scale_factor();
  if (bar.native_buttons) {
    LRESULT result = 0;
    if (DwmDefWindowProc(window, WM_NCHITTEST, wparam, lparam, &result)) return result;
  }
  const bool over_buttons = point.y < bar.height &&
      point.x >= client.right - std::ceil(stream.get_windows_buttons_width() * scale);
  if (bar.native_buttons && over_buttons) {
    // DwmDefWindowProc can decline hits on a maximized window. Use the same
    // button rectangles that Windows exposes to accessibility clients.
    TITLEBARINFOEX info{sizeof(info)};
    SendMessageW(window, WM_GETTITLEBARINFOEX, 0, reinterpret_cast<LPARAM>(&info));
    if (PtInRect(&info.rgrect[2], screen)) return HTMINBUTTON;
    if (PtInRect(&info.rgrect[3], screen)) return HTMAXBUTTON;
    if (PtInRect(&info.rgrect[5], screen)) return HTCLOSE;
  }
  if (!IsZoomed(window)) {
    const int padding = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, bar.dpi);
    const int x = GetSystemMetricsForDpi(SM_CXSIZEFRAME, bar.dpi) + padding;
    const int y = GetSystemMetricsForDpi(SM_CYSIZEFRAME, bar.dpi) + padding;
    const bool left = point.x < x, right = point.x >= client.right - x;
    if (point.y < y) return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
    // Windows 10 retains the native side and bottom borders outside the client.
    if (bar.native_buttons) {
      if (point.y >= client.bottom - y) return left ? HTBOTTOMLEFT : right ? HTBOTTOMRIGHT : HTBOTTOM;
      if (left) return HTLEFT;
      if (right) return HTRIGHT;
    }
  }
  if (!bar.native_buttons && over_buttons) return HTCLIENT;
  if (point.y < bar.height && point.x >= std::ceil(stream.get_windows_tabs_width() * scale))
    return HTCAPTION;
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
  if (!bar->native_buttons && message == WM_STYLECHANGING && static_cast<int>(wparam) == GWL_STYLE) {
    // Winit restores the overlapped window style on exit from fullscreen.
    reinterpret_cast<STYLESTRUCT*>(lparam)->styleNew &= ~WS_CAPTION;
  }
  const bool framed = HasFrame(style, bar->native_buttons);
  if (framed && message == WM_NCHITTEST && bar->height > 0) {
    if (auto stream = bar->stream.lock()) {
      const auto hit = HitTest(window, **stream, *bar, wparam, lparam);
      if (hit != HTNOWHERE) return hit;
    }
    // The outer resize border belongs to Windows, including beside Close.
    return DefSubclassProc(window, message, wparam, lparam);
  }
  if (framed && !bar->native_buttons) {
    if (message == WM_WINDOWPOSCHANGING && !IsIconic(window)) {
      auto& pos = *reinterpret_cast<WINDOWPOS*>(lparam);
      if (IsZoomed(window)) {
        const auto result = DefSubclassProc(window, message, wparam, lparam);
        FitMaximizedFrame(window, style, pos);
        return result;
      }
      // Winit reapplies the client size when Slint changes its minimum height.
      // Its async size request includes both borders, but only the bottom one
      // remains outside the client. Do not adjust interactive or saved bounds.
      constexpr UINT resize = SWP_ASYNCWINDOWPOS | SWP_NOMOVE;
      RECT frame{};
      if ((pos.flags & (resize | SWP_NOSIZE)) == resize &&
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
  } else if (framed) {
    if (message == WM_STYLECHANGING && static_cast<int>(wparam) == GWL_EXSTYLE) {
      // Winit rebuilds the extended style when restoring a decorated HWND.
      reinterpret_cast<STYLESTRUCT*>(lparam)->styleNew |= kCaptionEdge;
    } else if (message == WM_NCCALCSIZE && wparam && !IsZoomed(window) && !IsIconic(window)) {
      const LRESULT result = DefSubclassProc(window, message, wparam, lparam);
      RECT edge{};
      if (AdjustForCaptionEdge(window, edge)) {
        auto& client = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam)->rgrc[0];
        client.left -= edge.left;
        client.right -= edge.right;
        // Keep the client flush with the caption top. Retain the full vertical
        // frame allowance below it so restoring preserves the drawable size.
        client.bottom -= edge.bottom - edge.top;
      }
      return result;
    } else if (bar->height > 0) {
      LRESULT result = 0;
      if (DwmDefWindowProc(window, message, wparam, lparam, &result)) return result;
    }
  } else if (message == WM_NCCALCSIZE && wparam && IsZoomed(window)) {
    // Winit removes the frame for fullscreen but retains the maximized state.
    // Keep the proposed client rect so it also covers the taskbar.
    return 0;
  }
  switch (message) {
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
  if (bar->added_edge)
    SetWindowLongW(window, GWL_EXSTYLE, GetWindowLongW(window, GWL_EXSTYLE) & ~kCaptionEdge);
  if (!bar->native_buttons)
    SetWindowLongW(window, GWL_STYLE, GetWindowLongW(window, GWL_STYLE) | WS_CAPTION);
  MARGINS reset{};
  DwmExtendFrameIntoClientArea(window, &reset);
  SetWindowPos(window, nullptr, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

bool SupportsDwmCaptionButtons() {
  // Windows 10 OpenGL drivers can offset an undecorated drawable by one
  // caption. Keep winit's sizing frame there and remove only WS_CAPTION.
  using GetVersion = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
  const auto get_version = reinterpret_cast<GetVersion>(
      GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
  RTL_OSVERSIONINFOW version{};
  version.dwOSVersionInfoSize = sizeof(version);
  return get_version && get_version(&version) == 0 && version.dwBuildNumber >= 22000;
}
}  // namespace

template <typename Window>
void InitializeWindowsStreamTitlebar(const slint::ComponentHandle<Window>& stream) {
  stream->template global<ui::WindowsTitlebarTheme>().set_native_buttons(SupportsDwmCaptionButtons());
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
    const bool native_buttons = stream->template global<ui::WindowsTitlebarTheme>().get_native_buttons();
    const bool add_edge = native_buttons && !(GetWindowLongW(window, GWL_EXSTYLE) & kCaptionEdge);
    auto bar = std::make_unique<Titlebar<Window>>(slint::ComponentWeakHandle(stream), native_buttons, add_edge);
    data = reinterpret_cast<DWORD_PTR>(bar.get());
    if (!SetWindowSubclass(window, TitlebarProc<Window>, kTitlebarSubclassId, data)) return false;
    bar.release();  // The subclass owns its state until WM_NCDESTROY.
    if (!SetCaptionFrame(window, native_buttons)) {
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
