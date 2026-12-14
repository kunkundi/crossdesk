/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-02
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOWS_FULLSCREEN_SHORTCUT_H_
#define _WINDOWS_FULLSCREEN_SHORTCUT_H_

#include <windows.h>

#include <optional>

namespace crossdesk {

// Private thread message shared by the capture worker and the UI message hook.
inline constexpr UINT kWindowsKeyboardInputReady = WM_APP + 73;

class WindowsFullscreenShortcut {
 public:
  bool InProgress() const { return owns_f_; }
  bool AltGrHeld() const { return altgr_; }

  void Reset(bool inherited_altgr = false) {
    left_ctrl_time_.reset();
    altgr_ = inherited_altgr;
    owns_f_ = false;
  }

  template <typename Held, typename Request>
  bool Handle(int key, bool down, bool repeat, DWORD time, Held held, Request request) {
    // AltGr generates an adjacent left Ctrl and extended right Alt with the
    // same timestamp. Both modifier edges keep their usual forwarding path.
    if (key == VK_RMENU && !repeat)
      altgr_ = down && left_ctrl_time_ == time;
    left_ctrl_time_.reset();
    if (key == VK_LCONTROL && down && !repeat) left_ctrl_time_ = time;

    if (key != 'F') return false;
    if (owns_f_) {
      if (!down) owns_f_ = false;
      return true;
    }
    if (!down || repeat || altgr_) return false;
    if (!(held(VK_LCONTROL) || held(VK_RCONTROL)) ||
        !(held(VK_LMENU) || held(VK_RMENU)) ||
        held(VK_LSHIFT) || held(VK_RSHIFT) || held(VK_LWIN) || held(VK_RWIN))
      return false;
    owns_f_ = request();
    return owns_f_;
  }

 private:
  std::optional<DWORD> left_ctrl_time_;
  bool altgr_ = false;
  bool owns_f_ = false;
};

}  // namespace crossdesk

#endif
