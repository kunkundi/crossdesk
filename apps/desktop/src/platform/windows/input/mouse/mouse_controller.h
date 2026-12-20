/*
 * @Author: DI JUNKUN
 * @Date: 2023-12-14
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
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
  void ClearTouchTapHistory() override;
  void UpdateDisplayInfoList(
      const std::vector<DisplayInfo>& display_info_list) override;
  unsigned ReleasePressedButtons(unsigned mask = kAllMouseButtons) override;
  void ForgetPressedButtons(unsigned mask) { pressed_buttons_.fetch_and(~mask); }

 private:
  using Clock = std::chrono::steady_clock;
  enum class FingerRoute { native, desktop_icon, caption, interrupted_caption };
  struct FingerStroke {
    POINT down;
    POINT target;
    POINT last;
    SIZE drag_threshold;
    FingerRoute route;
    Clock::time_point down_time;
    Clock::time_point last_move{};
    bool dragging = false;

    bool UsesMouse() const {
      return route == FingerRoute::caption || route == FingerRoute::interrupted_caption;
    }
  };
  struct DesktopTap {
    POINT position;
    Clock::time_point time;
  };
  bool InjectSingleFinger(HSYNTHETICPOINTERDEVICE device, POINTER_TYPE_INFO& pointer,
                          TouchPhase phase, POINT virtual_origin);
  bool UpdateCaptionDrag(POINT point, TouchPhase phase, POINT virtual_origin);
  bool ReleaseCaptionDrag();
  std::optional<FingerStroke> finger_;
  std::optional<DesktopTap> last_tap_;
  Clock::time_point left_down_time_{};
  std::vector<DisplayInfo> display_info_list_;
  std::mutex display_info_mutex_;
  void* touch_device_ = nullptr;
  void* pen_device_ = nullptr;
  std::atomic<unsigned> pressed_buttons_{0};
};
}  // namespace crossdesk
#endif
