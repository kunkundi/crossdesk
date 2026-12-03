/*
 * @Author: DI JUNKUN
 * @Date: 2023-12-14
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DEVICE_CONTROLLER_H_
#define _DEVICE_CONTROLLER_H_

#include <cstdint>
#include <string>
#include <vector>

#include <remote_action.h>

#include "display_info.h"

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
  virtual int SendMouseCommand(RemoteAction remote_action,
                               int display_index) = 0;
  virtual bool SupportsNativeTouch() const { return false; }
  // Complete frame for one device. Unchanged contacts have phase stationary.
  virtual bool InjectTouch(const std::vector<TouchContact>&, const DisplayInfo&) { return false; }
  // Bits 0/1/2 are left/right/middle. Return the subset confirmed released,
  // including buttons already up. Must not require valid display geometry.
  virtual unsigned ReleasePressedButtons(unsigned mask = 7) = 0;
  virtual void UpdateDisplayInfoList(
      const std::vector<DisplayInfo>&) {}
};

enum class PenInputResult {
  applied,
  // Owned by another controller, or nothing to do.
  ignored,
  // The input desktop cannot receive native pen input (lock screen, UAC);
  // callers may fall back to mouse input.
  desktop_unavailable,
  failed,
};

// Native stylus injection. Implementations are thread-safe and keep the
// interaction alive (and time it out) on their own.
class PenController : public DeviceController {
 public:
  ~PenController() override = default;

  // |display| is the selected display in virtual-desktop pixels.
  virtual PenInputResult SendPenInput(const std::string& controller_id,
                                      const Pen& pen,
                                      const DisplayInfo& display) = 0;
  // Cancels the controller's interaction; an empty id cancels any owner.
  // Returns false only when an active interaction could not be ended.
  virtual bool ReleasePen(const std::string& controller_id) = 0;
};

class KeyboardCapturer : public DeviceController {
 public:
  ~KeyboardCapturer() override = default;

  virtual int Hook(OnKeyAction on_key_action, void* user_ptr) = 0;
  virtual int Unhook() = 0;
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
  virtual int SendKeyboardCommand(int key_code, bool is_down,
                                  uint32_t scan_code = 0,
                                  bool extended = false) = 0;

 private:
  OnLocalFullscreen on_local_fullscreen_ = nullptr;
};

}  // namespace crossdesk

#endif
