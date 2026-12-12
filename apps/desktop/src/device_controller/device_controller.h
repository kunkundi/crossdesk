/*
 * @Author: DI JUNKUN
 * @Date: 2023-12-14
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DEVICE_CONTROLLER_H_
#define _DEVICE_CONTROLLER_H_

#include <atomic>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include <remote_action.h>

#include "display_info.h"
#include "keyboard_layout_mode.h"

namespace crossdesk {

// int key_code, bool is_down, uint32_t scan_code, bool extended
using OnKeyAction = void (*)(int, bool, uint32_t, bool, void*);

struct LocalDisplaySwitchRequest {
  enum class Kind {
    previous,
    next,
    index,
  };
  Kind kind = Kind::next;
  int index = 0;  // 0-based tab index for Kind::index
};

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
  // Configured before Hook(), while the native capture thread is stopped.
  void SetTextCallback(std::function<void(std::string)> callback) {
    on_text_ = std::move(callback);
  }
  void SetLayoutMode(KeyboardLayoutMode mode) { layout_mode_ = mode; }
  void SetCaptureFilter(std::function<bool()> filter) {
    capture_filter_ = std::move(filter);
  }
  bool CaptureAllowed() const { return !capture_filter_ || capture_filter_(); }
  using OnLocalFullscreen = void (*)(void*);
  void SetLocalFullscreenCallback(OnLocalFullscreen callback) {
    on_local_fullscreen_ = callback;
  }
  bool RequestLocalFullscreen(void* user_ptr) const {
    if (!on_local_fullscreen_) return false;
    on_local_fullscreen_(user_ptr);
    return true;
  }
  using OnLocalDisplaySwitch = void (*)(LocalDisplaySwitchRequest, void*);
  void SetLocalDisplaySwitchCallback(OnLocalDisplaySwitch callback) {
    on_local_display_switch_ = callback;
  }
  void SetSwitchableDisplayCount(int count) {
    switchable_display_count_.store(count, std::memory_order_relaxed);
  }
  bool CanSwitchLocalDisplay(LocalDisplaySwitchRequest request) const {
    const int count = switchable_display_count_.load(std::memory_order_relaxed);
    if (count <= 1) return false;
    if (request.kind == LocalDisplaySwitchRequest::Kind::index)
      return request.index >= 0 && request.index < count;
    return true;
  }
  bool RequestLocalDisplaySwitch(LocalDisplaySwitchRequest request,
                                 void* user_ptr) const {
    if (!on_local_display_switch_ || !CanSwitchLocalDisplay(request))
      return false;
    on_local_display_switch_(request, user_ptr);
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
  std::function<void(std::string)> on_text_;
  bool UsesLayoutText() const { return layout_mode_ != KeyboardLayoutMode::Physical; }
  std::atomic<KeyboardLayoutMode> layout_mode_{KeyboardLayoutMode::Physical};

 private:
  std::function<bool()> capture_filter_;
  OnLocalFullscreen on_local_fullscreen_ = nullptr;
  OnLocalDisplaySwitch on_local_display_switch_ = nullptr;
  std::atomic<int> switchable_display_count_{0};
};

}  // namespace crossdesk

#endif
