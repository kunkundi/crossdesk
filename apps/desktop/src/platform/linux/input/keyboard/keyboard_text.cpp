#include "keyboard_capturer.h"

#include <X11/XKBlib.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>
#include <iconv.h>
#include <xkbcommon/xkbcommon.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <thread>

#include "../linux_evdev_keycode.h"
#include "../unicode_hex_input.h"
#include "platform.h"

namespace crossdesk {
namespace {

bool DecodeText(const std::string& text, std::vector<KeySym>& symbols) {
  if (text.empty() || text.size() > kMaxTextInputBytes) return false;
  iconv_t converter = iconv_open("WCHAR_T", "UTF-8");
  if (converter == (iconv_t)-1) return false;
  std::vector<wchar_t> chars(text.size());
  char* input = const_cast<char*>(text.data());
  char* output = reinterpret_cast<char*>(chars.data());
  size_t remaining = text.size(), capacity = chars.size() * sizeof(wchar_t);
  const auto result = iconv(converter, &input, &remaining, &output, &capacity);
  iconv_close(converter);
  if (result == static_cast<size_t>(-1) || remaining) return false;
  chars.resize(chars.size() - capacity / sizeof(wchar_t));
  for (size_t i = 0; i < chars.size(); ++i) {
    const auto ch = static_cast<uint32_t>(chars[i]);
    if (ch == '\r' || ch == '\n') {
      symbols.push_back(XK_Return);
      if (ch == '\r' && i + 1 < chars.size() && chars[i + 1] == '\n') ++i;
    } else if (ch == '\t') {
      symbols.push_back(XK_Tab);
    } else {
      if (ch < 0x20 || (ch >= 0x7f && ch < 0xa0) ||
          (ch >= 0xd800 && ch <= 0xdfff) || ch > 0x10ffff) return false;
      symbols.push_back(ch <= 0xff || ch == XK_EuroSign ? ch : 0x01000000 | ch);
    }
  }
  return true;
}

struct ServerGrab {
  explicit ServerGrab(Display* dpy) : display(dpy) { XGrabServer(display); }
  ~ServerGrab() { XUngrabServer(display); XFlush(display); }
  Display* display;
};

// Core X11 can duplicate levels/groups or pad a row with NoSymbol.
bool RowContainsOnly(const KeySym* row, int width, KeySym sym) {
  return std::find(row, row + width, sym) != row + width &&
         std::all_of(row, row + width, [sym](KeySym v) { return !v || v == sym; });
}

}  // namespace

unsigned int PlatformKeyboardCapturer::AssignTextKeycode(KeySym sym) {
  auto* display = display_;
  ServerGrab grab(display);
  int low, high, width;
  XDisplayKeycodes(display, &low, &high);
  std::unique_ptr<KeySym, decltype(&XFree)> rows(
      XGetKeyboardMapping(display, low, high - low + 1, &width), XFree);
  std::unique_ptr<XModifierKeymap, decltype(&XFreeModifiermap)> modifiers(
      XGetModifierMapping(display), XFreeModifiermap);
  if (!rows || !modifiers) return 0;
  char pressed[32]{};
  XQueryKeymap(display, pressed);
  const auto* mods = modifiers->modifiermap;
  const auto* end = mods + 8 * modifiers->max_keypermod;
  int selected = 0;
  auto oldest = std::chrono::steady_clock::now() - std::chrono::seconds(1);
  for (int code = high; code >= low; --code) {
    const auto* row = rows.get() + (code - low) * width;
    if (pressed[code / 8] & (1 << (code % 8)) ||
        std::find(mods, end, code) != end) continue;
    if (RowContainsOnly(row, width, NoSymbol)) {
      selected = code;
      break;
    }
    // Prefer unused rows. Reclaim our least recently used mapping between
    // bursts, after clients have had a chance to consume the preceding keys.
    auto owned = assigned_text_symbols_.find(code);
    if (owned != assigned_text_symbols_.end() && owned->second.last_use < oldest &&
        RowContainsOnly(row, width, owned->second.symbol)) {
      oldest = owned->second.last_use;
      selected = code;
    }
  }
  if (selected) {
    KeySym levels[] = {sym, sym};
    XChangeKeyboardMapping(display, selected, 2, levels, 1);
    assigned_text_symbols_[selected] = {sym, std::chrono::steady_clock::now()};
  }
  return selected;
}

void PlatformKeyboardCapturer::ReleaseTextKeycodes() {
  if (assigned_text_symbols_.empty()) return;
  ServerGrab grab(display_);
  for (const auto& [code, symbol] : assigned_text_symbols_) {
    int width;
    std::unique_ptr<KeySym, decltype(&XFree)> row(
        XGetKeyboardMapping(display_, code, 1, &width), XFree);
    if (row && RowContainsOnly(row.get(), width, symbol.symbol)) {
      KeySym empty = NoSymbol;
      XChangeKeyboardMapping(display_, code, 1, &empty, 1);
    }
  }
  assigned_text_symbols_.clear();
}

bool PlatformKeyboardCapturer::SupportsTextInput() const {
  if (!IsWaylandSession()) return display_ && x11_xtest_available_;
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
  std::call_once(text_backend_probe_, [this] {
    wayland_text_available_ = HasWaylandTextBackend(!LinuxUnicodeHexInputEnabled());
  });
  return wayland_text_available_;
#else
  return false;
#endif
}

int PlatformKeyboardCapturer::SendTextCommand(const std::string& text) {
  return SendTextCommand(text, {});
}

int PlatformKeyboardCapturer::SendTextCommand(const std::string& text,
                                             const TextInputContext& context) {
  const bool wayland = IsWaylandSession();
  if (wayland && LinuxUnicodeHexInputEnabled()) {
    const auto send = [this](int vk, bool down) {
      const int evdev = ResolveLinuxEvdevKeycodeFromWindowsKey(vk, 0, false);
      return evdev >= 0 && NotifyWaylandKeyboardKeycode(evdev, down ? 1 : 0);
    };
    const bool sent = SendLinuxUnicodeHexInput(
        text, send,
        [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); },
        [&] {
          // Validation precedes the portal prompt. Recheck the session after
          // the prompt in case the controller disconnected while it was open.
          return UseWaylandPortal() && (!context.can_continue || context.can_continue());
        },
        [&](int vk) {
          if (context.defer_release)
            context.defer_release(vk, [send, vk] { return send(vk, false); });
        });
    return sent ? 0 : -1;
  }

  std::vector<KeySym> symbols;
  if (!DecodeText(text, symbols)) return -1;
  if (!wayland) return SendX11Text(symbols);
  if (!UseWaylandPortal()) {
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
    // wlroots compositors can expose the virtual keyboard protocol without
    // implementing RemoteDesktop. A denied portal request stays denied.
    if (wayland_portal_unavailable_) return SendVirtualKeyboardText(symbols);
#endif
    return -1;
  }
  for (const auto sym : symbols) {
    if (!NotifyWaylandKeyboardKeysym(sym, 1)) return -1;
    if (!NotifyWaylandKeyboardKeysym(sym, 0)) {
      NotifyWaylandKeyboardKeysym(sym, 0);
      return -1;
    }
  }
  return 0;
}

int PlatformKeyboardCapturer::SendX11Text(const std::vector<KeySym>& symbols) {
  std::lock_guard lock(x11_injection_mutex_);
  if (!display_ || !x11_xtest_available_) return -1;
  XkbStateRec state{};
  if (XkbGetState(display_, XkbUseCoreKbd, &state) != Success ||
      (state.mods & (ControlMask | Mod1Mask | Mod4Mask))) return -1;
  const unsigned int mods = XkbBuildCoreState(state.mods, state.group);
  auto free_map = [](XkbDescPtr map) { XkbFreeKeyboard(map, XkbAllComponentsMask, True); };
  std::unique_ptr<XkbDescRec, decltype(free_map)> map(
      XkbGetMap(display_, XkbAllClientInfoMask, XkbUseCoreKbd), free_map);
  if (!map) return -1;
  const auto shift = XKeysymToKeycode(display_, XK_Shift_L);
  for (const auto sym : symbols) {
    KeyCode code = 0;
    bool add_shift = false;
    const auto unicode = xkb_keysym_to_utf32(sym);
    for (const bool shifted : {false, true}) {
      if (shifted && (!shift || (mods & ShiftMask))) break;
      for (int k = map->min_key_code; k <= map->max_key_code; ++k) {
        unsigned int consumed;
        KeySym actual;
        if (XkbTranslateKeyCode(map.get(), k, mods | (shifted ? ShiftMask : 0),
                                &consumed, &actual) &&
            (actual == sym || (unicode >= 0x20 && xkb_keysym_to_utf32(actual) == unicode))) {
          code = k;
          break;
        }
      }
      if (code) { add_shift = shifted; break; }
    }
    if (!code) {
      code = AssignTextKeycode(sym);
      if (!code) return -1;
      map.reset(XkbGetMap(display_, XkbAllClientInfoMask, XkbUseCoreKbd));
      if (!map) return -1;
    }
    auto owned = assigned_text_symbols_.find(code);
    if (owned != assigned_text_symbols_.end()) owned->second.last_use = std::chrono::steady_clock::now();
    if (add_shift) XTestFakeKeyEvent(display_, shift, True, 0);
    const bool down = XTestFakeKeyEvent(display_, code, True, 0);
    const bool up = XTestFakeKeyEvent(display_, code, False, 0);
    if (add_shift) XTestFakeKeyEvent(display_, shift, False, 0);
    if (!down || !up) return -1;
  }
  XSync(display_, False);
  return 0;
}

}  // namespace crossdesk
