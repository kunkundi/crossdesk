/*
 * @Author: DI JUNKUN
 * @Date: 2024-11-22
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _KEYBOARD_CAPTURER_H_
#define _KEYBOARD_CAPTURER_H_

#include <Windows.h>

#include <memory>
#include <optional>
#include <thread>

#include "device_controller.h"

namespace crossdesk {

class PlatformKeyboardCapturer final : public KeyboardCapturer {
 public:
  PlatformKeyboardCapturer() = default;
  ~PlatformKeyboardCapturer() override;

  int Hook(OnKeyAction on_key_action, void* user_ptr) override;
  int Unhook() override;
  bool IsHookActive() const override;
  bool ShouldRetryHook() const override;
  void SetLayoutMode(KeyboardLayoutMode mode) override;
  void SetInitialCapsLock(bool enabled) { initial_caps_lock_ = enabled; }
  void DrainPendingInput();
  void ObserveWindowKeyRelease(const MSG& message);
  bool SupportsTextInput() const override { return true; }
  int SendTextCommand(const std::string& text) override;
  int SendKeyboardCommand(int key_code, bool is_down, uint32_t scan_code = 0,
                          bool extended = false) override;

 private:
  struct Capture;
  std::optional<bool> initial_caps_lock_;
  std::shared_ptr<Capture> capture_;
  std::weak_ptr<Capture> retiring_;
  std::thread capture_thread_;
  OnKeyAction on_key_action_ = nullptr;
  void* user_ptr_ = nullptr;
};
}  // namespace crossdesk

#endif
