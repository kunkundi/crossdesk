#include "window_fullscreen_shortcut.h"

#include <utility>

#include "keyboard_state.h"
#include "platform/windows/input/windows_input_marker.h"

namespace crossdesk {

thread_local WindowFullscreenShortcut* WindowFullscreenShortcut::active_ = nullptr;

WindowFullscreenShortcut::~WindowFullscreenShortcut() {
  if (hook_) {
    UnhookWindowsHookEx(hook_);
    active_ = nullptr;
  }
}

bool WindowFullscreenShortcut::Start(std::function<bool(HWND)> request,
                                    std::function<void(const MSG&)> observe_release) {
  if (active_) return false;
  hook_ = SetWindowsHookExW(WH_GETMESSAGE, Filter, nullptr, GetCurrentThreadId());
  if (!hook_) return false;
  request_ = std::move(request);
  observe_release_ = std::move(observe_release);
  active_ = this;
  return true;
}

void WindowFullscreenShortcut::SetLockKeyHandler(
    std::function<bool(HWND, int, bool, bool)> handler) {
  lock_key_ = std::move(handler);
}

void WindowFullscreenShortcut::SetDisplaySwitchHandler(
    std::function<bool(HWND, const WindowsFullscreenShortcut::Action&)> handler) {
  display_switch_ = std::move(handler);
}

LRESULT CALLBACK WindowFullscreenShortcut::Filter(int code, WPARAM removal, LPARAM data) {
  if (code == HC_ACTION && removal == PM_REMOVE && active_) {
    auto& message = *reinterpret_cast<MSG*>(data);
    if (active_->Consume(message)) {
      message.message = WM_NULL;
      message.wParam = 0;
      message.lParam = 0;
    }
  }
  return CallNextHookEx(nullptr, code, removal, data);
}

bool WindowFullscreenShortcut::Consume(const MSG& message) {
  if (!message.hwnd && message.message == kWindowsKeyboardInputReady) {
    if (keyboard_wakeup_) keyboard_wakeup_();
    return true;
  }
  const bool down = message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN;
  if (!down && message.message != WM_KEYUP && message.message != WM_SYSKEYUP) return false;
  if (static_cast<ULONG_PTR>(GetMessageExtraInfo()) == kInjectedKeyboardInputMarker) return false;
  if (!down && observe_release_) observe_release_(message);
  const auto held = [](int key) { return (GetKeyState(key) & 0x8000) != 0; };
  int key = static_cast<int>(message.wParam);
  const WORD flags = HIWORD(message.lParam);
  const bool repeat = down && (flags & KF_REPEAT);
  // Slint does not report every lock key. Consume both edges here when
  // forwarding, including keys that Slint would otherwise report again.
  if (IsKeyboardLock(key) && lock_key_ && lock_key_(message.hwnd, key, down, repeat)) return true;
  if (key == VK_CONTROL) key = (flags & KF_EXTENDED) ? VK_RCONTROL : VK_LCONTROL;
  if (key == VK_MENU) key = (flags & KF_EXTENDED) ? VK_RMENU : VK_LMENU;
  if (target_ != message.hwnd ||
      (WindowsFullscreenShortcut::MatchAction(key) && down && !repeat && shortcut_.Owns(key))) {
    // Focus may have moved to another process, taking the previous key-up.
    target_ = message.hwnd;
    shortcut_.Reset(held(VK_LCONTROL) && held(VK_RMENU));
  }
  return shortcut_.Handle(key, down, repeat, message.time, held,
                          [&](const WindowsFullscreenShortcut::Action& action) {
                            if (action.kind == WindowsFullscreenShortcut::ActionKind::fullscreen)
                              return request_ && request_(message.hwnd);
                            return display_switch_ && display_switch_(message.hwnd, action);
                          });
}

}  // namespace crossdesk
