/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-02
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOWS_FULLSCREEN_SHORTCUT_H_
#define _WINDOWS_FULLSCREEN_SHORTCUT_H_

#include <windows.h>

#include <optional>

#include "local_shortcuts.h"

namespace crossdesk {

// Private thread message shared by the capture worker and the UI message hook.
inline constexpr UINT kWindowsKeyboardInputReady = WM_APP + 73;

class WindowsFullscreenShortcut {
 public:
  bool InProgress() const { return owned_key_ != 0; }
  int OwnedKey() const { return owned_key_; }
  bool Owns(int key, bool extended) const {
    return InProgress() && key == owned_key_ && (key != VK_RETURN || extended == keypad_enter_);
  }
  bool AltGrHeld() const { return altgr_; }

  void Reset(bool inherited_altgr = false) {
    left_ctrl_time_.reset();
    altgr_ = inherited_altgr;
    owned_key_ = 0;
  }

  template <typename Held, typename Request>
  bool Handle(int key, bool down, bool repeat, DWORD time, Held held, Request request,
              bool extended = false) {
    return HandlePress(key, down, repeat, time, extended, [&] {
      const int binding = shortcuts::native_fullscreen.load();
      return binding && key == (binding & shortcuts::kKeyMask) &&
             (key | shortcuts::HeldModifiers(held)) == binding && request();
    });
  }

  // The window hook also handles local actions when the video focus scope
  // isn't active. Keep AltGr, repeat and release ownership identical.
  template <typename Request>
  bool HandlePress(int key, bool down, bool repeat, DWORD time, bool extended, Request request) {
    // AltGr generates an adjacent left Ctrl and extended right Alt with the
    // same timestamp. Both modifier edges keep their usual forwarding path.
    if (key == VK_RMENU && !repeat)
      altgr_ = down && left_ctrl_time_ == time;
    left_ctrl_time_.reset();
    if (key == VK_LCONTROL && down && !repeat) left_ctrl_time_ = time;

    if (InProgress()) {
      if (!Owns(key, extended)) return false;
      if (!down) owned_key_ = 0;
      return true;
    }
    if (!down || repeat || altgr_ || !request()) return false;
    owned_key_ = key;
    keypad_enter_ = extended;
    return true;
  }

 private:
  std::optional<DWORD> left_ctrl_time_;
  bool altgr_ = false;
  int owned_key_ = 0;
  bool keypad_enter_ = false;
};

}  // namespace crossdesk

#endif
