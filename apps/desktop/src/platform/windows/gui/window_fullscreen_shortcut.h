/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-02
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOW_FULLSCREEN_SHORTCUT_H_
#define _WINDOW_FULLSCREEN_SHORTCUT_H_

#include <functional>
#include <utility>

#include "windows_fullscreen_shortcut.h"

namespace crossdesk {

// Inspect the Slint UI thread's key messages before TranslateMessage/IME.
class WindowFullscreenShortcut {
 public:
  ~WindowFullscreenShortcut();
  bool Start(std::function<bool(HWND)> request,
             std::function<void(const MSG&)> observe_release = {});
  void SetLockKeyHandler(std::function<bool(HWND, int, bool, bool)> handler);
  void SetKeyboardWakeup(std::function<void()> wake) { keyboard_wakeup_ = std::move(wake); }
  void SetDisplaySwitchHandler(
      std::function<bool(HWND, const WindowsFullscreenShortcut::Action&)> handler);
  bool InProgress(HWND window) const {
    // The release might have gone to another application during a focus change.
    return window == target_ && shortcut_.InProgress([](int vk) {
      return (GetAsyncKeyState(vk) & 0x8000) != 0;
    });
  }

 private:
  static LRESULT CALLBACK Filter(int code, WPARAM removal, LPARAM data);
  bool Consume(const MSG& message);
  static thread_local WindowFullscreenShortcut* active_;
  HHOOK hook_ = nullptr;
  HWND target_ = nullptr;
  WindowsFullscreenShortcut shortcut_;
  std::function<bool(HWND)> request_;
  std::function<void(const MSG&)> observe_release_;
  std::function<bool(HWND, int, bool, bool)> lock_key_;
  std::function<void()> keyboard_wakeup_;
  std::function<bool(HWND, const WindowsFullscreenShortcut::Action&)> display_switch_;
};

}  // namespace crossdesk

#endif
