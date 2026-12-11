/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-02
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOWS_FULLSCREEN_SHORTCUT_H_
#define _WINDOWS_FULLSCREEN_SHORTCUT_H_

#include <windows.h>

#include <bitset>
#include <optional>

namespace crossdesk {

// Private thread message shared by the capture worker and the UI message hook.
inline constexpr UINT kWindowsKeyboardInputReady = WM_APP + 73;

class WindowsFullscreenShortcut {
 public:
  enum class ActionKind {
    fullscreen,
    previous_display,
    next_display,
    select_display,
  };
  struct Action {
    ActionKind kind = ActionKind::fullscreen;
    int display_index = 0;  // 0-based (0..8) for select_display
  };

  static constexpr int kShortcutKeys[] = {
      'F',          VK_LEFT,     VK_RIGHT,    '1',         '2',
      '3',          '4',         '5',         '6',         '7',
      '8',          '9',         VK_NUMPAD1,  VK_NUMPAD2,  VK_NUMPAD3,
      VK_NUMPAD4,   VK_NUMPAD5,  VK_NUMPAD6,  VK_NUMPAD7,  VK_NUMPAD8,
      VK_NUMPAD9,
  };

  static std::optional<Action> MatchAction(int key) {
    if (key == 'F') return Action{ActionKind::fullscreen, 0};
    if (key == VK_LEFT) return Action{ActionKind::previous_display, 0};
    if (key == VK_RIGHT) return Action{ActionKind::next_display, 0};
    if (key >= '1' && key <= '9')
      return Action{ActionKind::select_display, key - '1'};
    if (key >= VK_NUMPAD1 && key <= VK_NUMPAD9)
      return Action{ActionKind::select_display, key - VK_NUMPAD1};
    return std::nullopt;
  }

  bool InProgress() const { return owned_keys_.any(); }
  template <typename Held>
  bool InProgress(Held held) const {
    for (const int key : kShortcutKeys) {
      if (owned_keys_.test(key) && held(key)) return true;
    }
    return false;
  }
  bool Owns(int key) const {
    return key >= 0 && key < 256 && owned_keys_.test(key);
  }
  void Release(int key) {
    if (key >= 0 && key < 256) owned_keys_.reset(key);
  }
  bool AltGrHeld() const { return altgr_; }

  void Reset(bool inherited_altgr = false) {
    left_ctrl_time_.reset();
    altgr_ = inherited_altgr;
    owned_keys_.reset();
  }

  template <typename Held, typename Request>
  bool Handle(int key, bool down, bool repeat, DWORD time, Held held, Request request) {
    // AltGr generates an adjacent left Ctrl and extended right Alt with the
    // same timestamp. Both modifier edges keep their usual forwarding path.
    if (key == VK_RMENU && !repeat)
      altgr_ = down && left_ctrl_time_ == time;
    left_ctrl_time_.reset();
    if (key == VK_LCONTROL && down && !repeat) left_ctrl_time_ = time;

    const auto action = MatchAction(key);
    if (!action) return false;
    if (Owns(key)) {
      if (!down) owned_keys_.reset(key);
      return true;
    }
    if (!down || repeat || altgr_) return false;
    if (!(held(VK_LCONTROL) || held(VK_RCONTROL)) ||
        !(held(VK_LMENU) || held(VK_RMENU)) ||
        held(VK_LSHIFT) || held(VK_RSHIFT) || held(VK_LWIN) || held(VK_RWIN))
      return false;
    const bool consumed = request(*action);
    if (consumed) owned_keys_.set(key);
    return consumed;
  }

 private:
  std::optional<DWORD> left_ctrl_time_;
  bool altgr_ = false;
  std::bitset<256> owned_keys_;
};

}  // namespace crossdesk

#endif
