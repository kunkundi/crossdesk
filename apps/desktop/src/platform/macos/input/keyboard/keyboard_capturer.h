/*
 * @Author: DI JUNKUN
 * @Date: 2024-11-22
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _KEYBOARD_CAPTURER_H_
#define _KEYBOARD_CAPTURER_H_

#include <ApplicationServices/ApplicationServices.h>

#include "device_controller.h"
#include "mac_fullscreen_shortcut.h"
#include "macos_keyboard_modifier_state.h"

namespace crossdesk {

class PlatformKeyboardCapturer final : public KeyboardCapturer {
 public:
  PlatformKeyboardCapturer();
  ~PlatformKeyboardCapturer() override;

 public:
  int Hook(OnKeyAction on_key_action, void* user_ptr) override;
  int Unhook() override;
  bool IsHookActive() const override {
    return event_tap_ && CGEventTapIsEnabled(event_tap_);
  }
  bool SupportsTextInput() const override { return true; }
  int SendTextCommand(const std::string& text) override;
  int SendKeyboardCommand(int key_code, bool is_down,
                          uint32_t scan_code = 0,
                          bool extended = false) override;
  bool ConsumeLocalFullscreenKey(CGKeyCode key_code, CGEventRef event,
                                 bool is_down);
  void ForwardModifierChange(CGKeyCode key_code, CGEventFlags flags);
  // Re-arms the tap after the system disables it and reports whether the tap
  // is serving events again. Called from the tap callback itself.
  bool ReEnableEventTap(bool timed_out);

 private:
  CFMachPortRef event_tap_ = nullptr;
  CFRunLoopSourceRef run_loop_source_ = nullptr;
  MacFullscreenShortcut fullscreen_shortcut_;
  CGEventFlags captured_modifier_sides_ = 0;

 public:
  bool caps_lock_flag_ = false;
  int fn_key_code_ = 0x3F;
  MacKeyboardModifierState injected_modifier_state_;
};
}  // namespace crossdesk
#endif
