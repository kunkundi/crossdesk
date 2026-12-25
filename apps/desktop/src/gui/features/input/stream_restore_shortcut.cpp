#include "stream_restore_shortcut.h"

#include "local_shortcuts.h"

#if defined(_WIN32)
#include <windows.h>
#include <commctrl.h>
#elif defined(__APPLE__)
#include <Carbon/Carbon.h>
#include <map>
#elif defined(__linux__) && !defined(__OHOS__)
#include <X11/XKBlib.h>
#include <map>

#include "platform.h"
#include "platform/linux/common/x11_error_trap.h"
#endif

namespace crossdesk {

#if defined(__APPLE__)
extern std::map<int, int> vkCodeToCGKeyCode;
#elif defined(__linux__) && !defined(__OHOS__)
extern std::map<int, int> vkCodeToX11KeySym;
std::unique_ptr<StreamRestoreShortcut> RegisterWaylandRestoreShortcut(
    int chord, const std::string& label);
#endif

namespace {

#if defined(_WIN32)
class WindowsRestoreShortcut final : public StreamRestoreShortcut {
 public:
  bool Start(int chord) {
    key_ = chord & shortcuts::kKeyMask;
    const UINT mods = MOD_NOREPEAT | ((chord & shortcuts::kCtrl) ? MOD_CONTROL : 0) |
        ((chord & shortcuts::kAlt) ? MOD_ALT : 0) | ((chord & shortcuts::kShift) ? MOD_SHIFT : 0) |
        ((chord & shortcuts::kMeta) ? MOD_WIN : 0);
    // A message-only window survives changes to the main window and tray.
    window_ = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE,
                              nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window_ || !SetWindowSubclass(window_, Handle, 1, reinterpret_cast<DWORD_PTR>(this)))
      return false;
    return RegisterHotKey(window_, 1, mods, key_) != FALSE;
  }

  ~WindowsRestoreShortcut() override {
    if (window_) {
      UnregisterHotKey(window_, 1);
      RemoveWindowSubclass(window_, Handle, 1);
      DestroyWindow(window_);
    }
  }

  State Poll() override {
    return pressed_ && !(GetAsyncKeyState(key_) & 0x8000) ? State::Triggered : State::Waiting;
  }

 private:
  static LRESULT CALLBACK Handle(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) {
    if (msg == WM_HOTKEY && wp == 1) {
      reinterpret_cast<WindowsRestoreShortcut*>(data)->pressed_ = true;
      return 0;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
  }

  HWND window_ = nullptr;
  int key_ = 0;
  bool pressed_ = false;
};
#elif defined(__APPLE__)
class MacRestoreShortcut final : public StreamRestoreShortcut {
 public:
  bool Start(int chord) {
    const auto key = vkCodeToCGKeyCode.find(chord & shortcuts::kKeyMask);
    if (key == vkCodeToCGKeyCode.end()) return false;
    const UInt32 mods = ((chord & shortcuts::kCtrl) ? controlKey : 0) |
        ((chord & shortcuts::kAlt) ? optionKey : 0) | ((chord & shortcuts::kShift) ? shiftKey : 0) |
        ((chord & shortcuts::kMeta) ? cmdKey : 0);
    const EventTypeSpec events[] = {{kEventClassKeyboard, kEventHotKeyPressed},
                                    {kEventClassKeyboard, kEventHotKeyReleased}};
    if (InstallApplicationEventHandler(Handle, 2, events, this, &handler_) != noErr) return false;
    return RegisterEventHotKey(key->second, mods, kId, GetApplicationEventTarget(), 0, &hotkey_) == noErr;
  }

  ~MacRestoreShortcut() override {
    if (hotkey_) UnregisterEventHotKey(hotkey_);
    if (handler_) RemoveEventHandler(handler_);
  }

  State Poll() override { return released_ ? State::Triggered : State::Waiting; }

 private:
  static OSStatus Handle(EventHandlerCallRef, EventRef event, void* data) {
    EventHotKeyID id{};
    if (GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, nullptr,
                          sizeof(id), nullptr, &id) != noErr ||
        id.signature != kId.signature || id.id != kId.id) return eventNotHandledErr;
    auto& self = *static_cast<MacRestoreShortcut*>(data);
    if (GetEventKind(event) == kEventHotKeyPressed) self.pressed_ = true;
    else if (self.pressed_) self.released_ = true;
    return noErr;
  }

  static constexpr EventHotKeyID kId{0x43445357, 1};  // CDSW
  EventHandlerRef handler_ = nullptr;
  EventHotKeyRef hotkey_ = nullptr;
  bool pressed_ = false;
  bool released_ = false;
};
#elif defined(__linux__) && !defined(__OHOS__)
class X11RestoreShortcut final : public StreamRestoreShortcut {
 public:
  bool Start(int chord) {
    const auto symbol = vkCodeToX11KeySym.find(chord & shortcuts::kKeyMask);
    if (symbol == vkCodeToX11KeySym.end()) return false;
    display_ = XOpenDisplay(nullptr);
    if (!display_) return false;
    key_ = XKeysymToKeycode(display_, symbol->second);
    if (!key_) return false;  // Zero means AnyKey to XGrabKey.
    const unsigned mods = ((chord & shortcuts::kCtrl) ? ControlMask : 0) |
        ((chord & shortcuts::kAlt) ? Mod1Mask : 0) | ((chord & shortcuts::kShift) ? ShiftMask : 0) |
        ((chord & shortcuts::kMeta) ? Mod4Mask : 0);
    Bool supported = False;
    XkbSetDetectableAutoRepeat(display_, True, &supported);
    ScopedX11ErrorTrap trap(display_);
    // Ignore Caps Lock and Num Lock without taking any other chords.
    for (int locks : {0, LockMask, Mod2Mask, LockMask | Mod2Mask})
      XGrabKey(display_, key_, mods | locks, DefaultRootWindow(display_), False,
               GrabModeAsync, GrabModeAsync);
    return trap.SyncAndGetError() == 0;
  }

  ~X11RestoreShortcut() override {
    if (display_) XCloseDisplay(display_);  // Also releases any partial grabs on failure.
  }

  State Poll() override {
    while (XPending(display_)) {
      XEvent event{};
      XNextEvent(display_, &event);
      if (event.type == KeyRelease && event.xkey.keycode == key_) return State::Triggered;
    }
    return State::Waiting;
  }

 private:
  Display* display_ = nullptr;
  KeyCode key_ = 0;
};
#endif

}  // namespace

std::unique_ptr<StreamRestoreShortcut> StreamRestoreShortcut::Register(
    int chord, [[maybe_unused]] const std::string& label) {
  if (!chord || !shortcuts::Valid(shortcuts::ToggleWindow, chord)) return nullptr;
#if defined(_WIN32)
  auto shortcut = std::make_unique<WindowsRestoreShortcut>();
#elif defined(__APPLE__)
  auto shortcut = std::make_unique<MacRestoreShortcut>();
#elif defined(__linux__) && !defined(__OHOS__)
  if (IsWaylandSession()) return RegisterWaylandRestoreShortcut(chord, label);
  auto shortcut = std::make_unique<X11RestoreShortcut>();
#endif
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  if (shortcut->Start(chord)) return shortcut;
#endif
  return nullptr;
}

}  // namespace crossdesk
