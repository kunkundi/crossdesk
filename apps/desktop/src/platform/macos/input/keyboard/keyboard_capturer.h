/*
 * @Author: DI JUNKUN
 * @Date: 2024-11-22
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _KEYBOARD_CAPTURER_H_
#define _KEYBOARD_CAPTURER_H_

#include <ApplicationServices/ApplicationServices.h>

#include <chrono>
#include <functional>
#include <optional>
#include <unordered_map>

#include "captured_key_press.h"
#include "device_controller.h"
#include "mac_fullscreen_shortcut.h"
#include "../macos_keyboard_modifier_state.h"

namespace crossdesk {

class PlatformKeyboardCapturer final : public KeyboardCapturer {
 public:
  PlatformKeyboardCapturer();
  ~PlatformKeyboardCapturer() override;

 public:
  int Hook(OnKeyAction on_key_action, void* user_ptr) override;
  int Unhook() override;
  bool IsHookActive() const override {
    return keys_.Enabled() && modifiers_.Enabled() &&
           (!releases_.port || releases_.Enabled());
  }
  bool HandleWindowKey(CGEventRef event);
  static KeyboardKey ResolveTypingKey(CGKeyCode key, CGEventRef event);
  void SetSystemKeyCallback(std::function<bool(MacSystemKey)> callback) {
    on_system_key_ = std::move(callback);
  }
  bool CaptureSystemKey(CGKeyCode key, MacSystemKey action, CGEventRef event, bool down);
  bool SupportsTextInput() const override { return true; }
  int SendTextCommand(const std::string& text) override;
  int SendKeyboardCommand(int key_code, bool is_down,
                          uint32_t scan_code = 0,
                          bool extended = false) override;
  int SendKeyWithModifiers(const KeyboardKey& key, bool down, CGEventFlags modifiers);
  bool ConsumeLocalFullscreenKey(CGKeyCode key_code, CGEventRef event,
                                 bool is_down);
  void ForwardModifierChange(CGKeyCode key_code, CGEventFlags flags,
                             CGEventTimestamp time);
  void ObserveCapsLock(CGKeyCode key, CGEventType type, CGEventRef event,
                       CGEventFlags flags);
  void FlushPendingCapsLock(std::chrono::steady_clock::time_point now);
  void ForwardKey(CGKeyCode native, KeyboardKey key, bool down, CGEventTimestamp time,
                  CGEventFlags flags);
  bool HasCapturedKey(CGKeyCode key) const { return presses_.count(key) != 0; }
  std::optional<CGEventTimestamp> CapturedKeyTime(CGKeyCode key, CGEventRef event) const;
  bool CaptureLayoutText(CGKeyCode key, CGEventRef event, bool down);
  void ObserveKeyRelease(CGKeyCode native, CGEventTimestamp time, CGEventRef event = nullptr);
  void ReleaseCapturedKeys(CGEventFlags flags, CGEventTimestamp time);
  void ObserveModifierFlags(CGEventFlags flags, CGEventTimestamp time,
                            CGEventType type, int changing_key = -1);

 private:
  void ForwardCapsLock(bool locked);
  bool InjectedCapsLockActive() const;
  static CGEventRef CreateExtendedKeyEvent(int vk, bool down, CGEventFlags modifiers);
  struct KeyPress : CapturedKeyPress<CGEventTimestamp> {
    KeyPress(KeyboardKey key, CGEventTimestamp time, CGEventFlags modifiers = 0)
        : CapturedKeyPress{key, time}, inferred_modifiers(modifiers) {}
    CGEventFlags inferred_modifiers;
  };
  CGEventFlags ModifierSides(CGEventFlags flags) const;
  void SyncModifiers(CGEventFlags allowed_inferred);

  struct EventTap {
    bool Install(CFMachPortRef tap);
    bool Enabled() const { return port && CGEventTapIsEnabled(port); }
    void Reset();

    CFMachPortRef port = nullptr;
    CFRunLoopSourceRef source = nullptr;
  };
  EventTap keys_, modifiers_, releases_;
  CGEventTimestamp last_local_event_ = 0;
  std::unordered_map<CGKeyCode, KeyPress> presses_;
  std::function<bool(MacSystemKey)> on_system_key_;
  MacFullscreenShortcut fullscreen_shortcut_;
  int64_t key_zero_source_ = 0;
  // A typing tool can keep posting text while the physical A is held.
  struct {
    int64_t source = 0;
    CGEventTimestamp last_down = 0;
  } posted_text_;
  CFDataRef text_layout_ = nullptr;
  UInt32 dead_key_state_ = 0;
  CGEventFlags captured_modifier_sides_ = 0;
  CGEventFlags forwarded_modifier_sides_ = 0;
  bool caps_lock_flag_ = false;
  std::optional<std::chrono::steady_clock::time_point> caps_lock_deadline_;
  MacKeyboardModifierState standalone_modifiers_;
  bool injected_caps_lock_ = false;
  std::chrono::steady_clock::time_point caps_lock_settle_until_{};
};
}  // namespace crossdesk
#endif
