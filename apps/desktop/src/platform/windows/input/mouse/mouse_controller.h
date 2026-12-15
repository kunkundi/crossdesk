/*
 * @Author: DI JUNKUN
 * @Date: 2023-12-14
 * Copyright (c) 2023 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MOUSE_CONTROLLER_H_
#define _MOUSE_CONTROLLER_H_

#include <Windows.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <vector>

#include <remote_action.h>

#include "device_controller.h"
#include "display_info.h"

namespace crossdesk {

class PlatformMouseController final : public MouseController {
 public:
  PlatformMouseController();
  virtual ~PlatformMouseController();

 public:
  virtual int Init(std::vector<DisplayInfo> display_info_list);
  virtual int Destroy();
  int SendMouseCommand(RemoteAction remote_action, int display_index,
                       uint64_t modifier_flags = 0) override;
  bool SupportsNativeTouch() const override;
  bool InjectTouch(const std::vector<TouchContact>& frame, const DisplayInfo& display) override;
  void ClearTouchTapHistory() override { last_tap_.reset(); }
  void UpdateDisplayInfoList(
      const std::vector<DisplayInfo>& display_info_list) override;
  unsigned ReleasePressedButtons(unsigned mask = kAllMouseButtons) override;
  void ForgetPressedButtons(unsigned mask) { pressed_buttons_.fetch_and(~mask); }

 private:
  using Clock = std::chrono::steady_clock;
  enum class TapTarget { none, desktop_icon, caption_button };
  struct FingerStroke {
    POINT down;
    POINT target;
    POINT last;
    SIZE drag_threshold;
    TapTarget tap_target;
    HWND hold_window;
    Clock::time_point down_time;
    Clock::time_point last_move{};
    bool dragging = false;
    HWND caption_window = nullptr;
  };
  struct DesktopTap {
    POINT position;
    Clock::time_point time;
  };
  bool InjectSingleFinger(HSYNTHETICPOINTERDEVICE device, POINTER_TYPE_INFO& pointer,
                          TouchPhase phase, POINT virtual_origin);
  std::optional<FingerStroke> finger_;
  std::optional<DesktopTap> last_tap_;
  std::vector<DisplayInfo> display_info_list_;
  std::mutex display_info_mutex_;
  void* touch_device_ = nullptr;
  void* pen_device_ = nullptr;
  std::atomic<unsigned> pressed_buttons_{0};
};
}  // namespace crossdesk
#endif
