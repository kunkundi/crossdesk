/*
 * @Author: DI JUNKUN
 * @Date: 2024-11-22
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _KEYBOARD_CAPTURER_H_
#define _KEYBOARD_CAPTURER_H_

#include <Windows.h>

#include <array>
#include <atomic>
#include <bitset>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "device_controller.h"
#include "captured_key_press.h"
#include "windows_fullscreen_shortcut.h"
#include "../windows_raw_keyboard_guard.h"

namespace crossdesk {

class PlatformKeyboardCapturer final : public KeyboardCapturer {
 public:
  PlatformKeyboardCapturer() = default;
  ~PlatformKeyboardCapturer() override;

  int Hook(OnKeyAction on_key_action, void* user_ptr) override;
  int Unhook() override;
  bool UnhookFor(std::chrono::milliseconds timeout) override;
  void WaitForExit() override;
  bool IsHookActive() const override;
  void ObserveWindowKeyRelease(const MSG& message);
  bool SupportsTextInput() const override { return true; }
  int SendTextCommand(const std::string& text) override;
  int SendKeyboardCommand(int key_code, bool is_down, uint32_t scan_code = 0,
                          bool extended = false) override;

 private:
  template <bool Alternate>
  static LRESULT CALLBACK KeyboardHookProc(int code, WPARAM message,
                                           LPARAM data);
  static thread_local PlatformKeyboardCapturer* active_capturer_;

  void CaptureThreadMain();
  void ClearAfterCaptureExit();
  bool RenewKeyboardHook();
  void RemoveKeyboardHook();
  void SnapshotLocalKeys();
  void ForwardLocalModifiers();
  void ReleaseCapturedKeys();
  void DrainWindowKeyReleases();
  void RecoverWindowKeyRelease(size_t slot, DWORD time);
  void ForwardKey(int code, bool down, uint32_t scan_code, bool extended);
  bool CaptureLayoutText(int code, uint32_t scan_code);
  void CancelDeadKey();
  bool HandleKeyboardInput(WPARAM message, const KBDLLHOOKSTRUCT& keyboard,
                           HWND foreground_window);

  OnKeyAction on_key_action_ = nullptr;
  void* user_ptr_ = nullptr;
  HWND capture_window_ = nullptr;
  DWORD capture_window_thread_ = 0;
  std::atomic<bool> hook_active_{false};
  std::atomic<bool> stop_requested_{false};
  std::atomic<bool> retired_{false};
  std::atomic<ULONGLONG> last_hook_pump_tick_{0};
  HHOOK keyboard_hook_ = nullptr;
  bool alternate_hook_ = false;
  WindowsRawKeyboardGuard raw_keyboard_guard_;
  WindowsFullscreenShortcut fullscreen_shortcut_;
  HHOOK retired_hook_ = nullptr;
  std::array<bool, 256> local_keys_down_{};
  std::array<CapturedKeyPress<DWORD>, 256> captured_keys_{};
  std::bitset<256> text_keys_;
  HKL dead_key_layout_ = nullptr;
  bool caps_lock_ = false;
  CapturedKeyPress<DWORD> fullscreen_press_{};
  std::thread capture_thread_;
  DWORD capture_thread_id_ = 0;
  bool capture_start_complete_ = false;
  bool capture_start_succeeded_ = false;
  bool capture_thread_exited_ = true;
  std::mutex capture_state_mutex_;
  std::vector<std::pair<int, DWORD>> window_key_releases_;
  std::condition_variable capture_start_condition_;
  std::condition_variable capture_exit_condition_;
};
}  // namespace crossdesk

#endif
