/*
 * @Author: DI JUNKUN
 * @Date: 2025-05-07
 * Copyright (c) 2025 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MOUSE_CONTROLLER_H_
#define _MOUSE_CONTROLLER_H_

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <remote_action.h>

#include "device_controller.h"
#include "display_info.h"

struct DBusConnection;
struct DBusMessageIter;
struct _XDisplay;

namespace crossdesk {

class PlatformMouseController final : public MouseController {
 public:
  PlatformMouseController();
  virtual ~PlatformMouseController();

 public:
  static constexpr int kPortalRefused = -4;
  virtual int Init(std::vector<DisplayInfo> display_info_list);
  virtual int Destroy();
  int SendMouseCommand(RemoteAction remote_action, int display_index,
                       uint64_t modifier_flags = 0) override;
  bool SupportsNativeTouch() const override;
  bool UsesWaylandPointer() const override { return use_wayland_portal_; }
  // When capture owns the portal, input must never request separate consent.
  void RequireSharedWaylandSession() { require_shared_wayland_session_ = true; }
  bool InvalidateWaylandSession() {
    if (!use_wayland_portal_) return false;
    // Closing the portal releases its buttons. Destroy must not retry each
    // button against the revoked session on the UI thread.
    pressed_buttons_ = 0;
    return true;
  }
  bool InjectTouch(const std::vector<TouchContact>& frame, const DisplayInfo& display) override;
  unsigned ReleasePressedButtons(unsigned mask = kAllMouseButtons) override;
  void UpdateDisplayInfoList(const std::vector<DisplayInfo>& display_info_list);

 private:
  void SimulateKeyDown(int kval);
  void SimulateKeyUp(int kval);
  int PositionX11Pointer(const Mouse& mouse, int display_index);
  void SimulateMouseWheel(int direction_button, int count);
  void OpenX11Touchscreen();
  void UpdateX11TouchBounds();
  bool InjectWaylandTouch(const std::vector<TouchContact>& frame, const DisplayInfo& display);
  int touch_fd_ = -1;
  std::string touch_device_name_;
  uint32_t touch_slots_ = 0;
  bool wayland_touch_granted_ = false;
  bool InitWaylandPortal();
  void CleanupWaylandPortal();
  int SendWaylandMouseCommand(const Mouse& mouse, int display_index,
                              bool require_absolute = false);
  void OnWaylandDisplayInfoListUpdated();
  bool NotifyWaylandPointerMotion(double dx, double dy);
  bool NotifyWaylandPointerMotionAbsolute(uint32_t stream, double x, double y);
  bool NotifyWaylandPointerButton(int button, uint32_t state);
  bool NotifyWaylandPointerAxisDiscrete(uint32_t axis, int32_t steps);
  bool SendWaylandPortalVoidCall(
      const char* method_name,
      const std::function<void(DBusMessageIter*)>& append_args);

  _XDisplay* display_ = nullptr;
  std::vector<DisplayInfo> display_info_list_;
  int screen_width_ = 0;
  int screen_height_ = 0;
  bool use_wayland_portal_ = false;
  unsigned pressed_buttons_ = 0;

  DBusConnection* dbus_connection_ = nullptr;
  std::string wayland_session_handle_;
  int last_display_index_ = -1;
  double last_wayland_x_ = -1.0;
  double last_wayland_y_ = -1.0;
  bool logged_wayland_display_info_ = false;
  uintptr_t last_logged_wayland_stream_ = 0;
  int last_logged_wayland_width_ = 0;
  int last_logged_wayland_height_ = 0;
  bool wayland_absolute_disabled_logged_ = false;
  uint32_t wayland_absolute_stream_id_ = 0;
  int wayland_portal_space_width_ = 0;
  int wayland_portal_space_height_ = 0;
  double wayland_absolute_scale_ = 1.0;
  bool wayland_portal_unavailable_ = false;
  bool require_shared_wayland_session_ = false;
  bool using_shared_wayland_session_ = false;
};
}  // namespace crossdesk
#endif
