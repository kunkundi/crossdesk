/*
 * @Author: DI JUNKUN
 * @Date: 2023-12-14
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DEVICE_CONTROLLER_H_
#define _DEVICE_CONTROLLER_H_

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include <remote_action.h>

#include "display_info.h"
#include "keyboard_layout_mode.h"

namespace crossdesk {

// int key_code, bool is_down, uint32_t scan_code, bool extended
using OnKeyAction = void (*)(int, bool, uint32_t, bool, void*);

class DeviceController {
 public:
  virtual ~DeviceController() = default;
};

class MouseController : public DeviceController {
 public:
  ~MouseController() override = default;

  virtual int Init(std::vector<DisplayInfo> display_info_list) = 0;
  virtual int Destroy() = 0;
  // Native modifier flags from the sending session, for backends that set them per event.
  virtual int SendMouseCommand(RemoteAction remote_action, int display_index,
                               uint64_t modifier_flags = 0) = 0;
  virtual bool SupportsNativeTouch() const { return false; }
  virtual bool UsesWaylandPointer() const { return false; }
  // Complete frame for one device. Unchanged contacts have phase stationary.
  virtual bool InjectTouch(const std::vector<TouchContact>&, const DisplayInfo&) { return false; }
  virtual void ClearTouchTapHistory() {}
  // Bits 0/1/2 are left/right/middle. Return the subset confirmed released,
  // including buttons already up. Must not require valid display geometry.
  virtual unsigned ReleasePressedButtons(unsigned mask = 7) = 0;
  virtual void UpdateDisplayInfoList(
      const std::vector<DisplayInfo>&) {}
};

// Hooks for multi-event text injection, called synchronously by the input worker.
struct TextInputContext {
  std::function<bool()> can_continue;
  // Keep the native release operation so retries use the same input backend.
  std::function<void(int, std::function<bool()>)> defer_release;
};

class KeyboardCapturer : public DeviceController {
 public:
  ~KeyboardCapturer() override = default;

  virtual int Hook(OnKeyAction on_key_action, void* user_ptr) = 0;
  virtual int Unhook() = 0;
  virtual bool UnhookFor(std::chrono::milliseconds timeout) {
    (void)timeout;
    return Unhook() == 0;
  }
  virtual void WaitForExit() { (void)Unhook(); }
  void SetCallbackLifetime(std::shared_ptr<void> lifetime) {
    callback_lifetime_ = std::move(lifetime);
  }
  // Configured before Hook(), while the native capture thread is stopped.
  void SetTextCallback(std::function<void(std::string)> callback) {
    on_text_ = std::move(callback);
  }
  void SetLayoutMode(KeyboardLayoutMode mode) { layout_mode_ = mode; }
  // Publish an immutable snapshot; the UI and native capture thread can update
  // and query the pointer filter concurrently without racing std::function.
  void SetCaptureFilter(std::function<bool()> filter) {
    std::shared_ptr<const std::function<bool()>> snapshot;
    if (filter) snapshot = std::make_shared<const std::function<bool()>>(std::move(filter));
    std::atomic_store_explicit(&capture_filter_, std::move(snapshot),
                               std::memory_order_release);
  }
  bool CaptureAllowed() const {
    const auto filter = std::atomic_load_explicit(&capture_filter_,
                                                   std::memory_order_acquire);
    return !filter || (*filter)();
  }
  using OnLocalFullscreen = void (*)(void*);
  void SetLocalFullscreenCallback(OnLocalFullscreen callback) {
    on_local_fullscreen_ = callback;
  }
  bool RequestLocalFullscreen(void* user_ptr) const {
    if (!on_local_fullscreen_) return false;
    on_local_fullscreen_(user_ptr);
    return true;
  }
  // Backends with an asynchronous capture loop override this so the UI can
  // fall back to window events if that loop stops unexpectedly.
  virtual bool IsHookActive() const { return true; }
  // Permission-denied backends can wait for an OS grant notification rather
  // than repeatedly releasing held fallback keys to retry an impossible hook.
  virtual bool ShouldRetryHook() const { return true; }
  virtual bool SupportsTextInput() const { return false; }
  virtual int SendTextCommand(const std::string&) { return -1; }
  virtual int SendTextCommand(const std::string& text, const TextInputContext&) {
    return SendTextCommand(text);
  }
  virtual int SendKeyboardCommand(int key_code, bool is_down,
                                  uint32_t scan_code = 0,
                                  bool extended = false) = 0;

 protected:
  std::shared_ptr<void> callback_lifetime_;
  std::function<void(std::string)> on_text_;
  bool UsesLayoutText() const { return layout_mode_ != KeyboardLayoutMode::Physical; }
  std::atomic<KeyboardLayoutMode> layout_mode_{KeyboardLayoutMode::Physical};

 private:
  std::shared_ptr<const std::function<bool()>> capture_filter_;
  OnLocalFullscreen on_local_fullscreen_ = nullptr;
};

}  // namespace crossdesk

#endif
