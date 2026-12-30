#include "mouse_controller.h"

#include <remote_action.h>

#include <algorithm>
#include <array>
#include <cmath>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/XInput2.h>
#include <unistd.h>
#include <cerrno>
#include <fcntl.h>
#include <linux/uinput.h>
#include <cstring>

#include "platform.h"
#include "rd_log.h"

namespace crossdesk {
namespace {
// X11 reserves buttons 4 through 7 for vertical and horizontal scrolling.
constexpr std::array<unsigned, kMouseButtonCount> kX11Buttons{1, 3, 2, 8, 9};
}  // namespace

PlatformMouseController::PlatformMouseController() {}

PlatformMouseController::~PlatformMouseController() { Destroy(); }

int PlatformMouseController::Init(std::vector<DisplayInfo> display_info_list) {
  display_info_list_ = display_info_list;

  if (require_shared_wayland_session_ || IsWaylandSession()) {
    if (InitWaylandPortal()) {
      use_wayland_portal_ = true;
      LOG_INFO("Mouse controller initialized with Wayland portal backend");
      return 0;
    }
    if (require_shared_wayland_session_) return 1;
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
    if (!wayland_portal_unavailable_) return kPortalRefused;
#endif
    LOG_WARN(
        "Wayland mouse control init failed, falling back to X11/XTest backend");
  }

  display_ = XOpenDisplay(NULL);
  if (!display_) {
    LOG_ERROR("Cannot connect to X server");
    return -1;
  }

  int event_base, error_base, major_version, minor_version;
  if (!XTestQueryExtension(display_, &event_base, &error_base, &major_version,
                           &minor_version)) {
    LOG_ERROR("XTest extension not available");
    XCloseDisplay(display_);
    display_ = nullptr;
    return -2;
  }

  if (!IsWaylandSession() && DisplayString(display_)[0] == ':') OpenX11Touchscreen();
  return 0;
}

void PlatformMouseController::UpdateDisplayInfoList(
    const std::vector<DisplayInfo>& display_info_list) {
  if (display_info_list.empty()) {
    return;
  }

  display_info_list_ = display_info_list;
  if (use_wayland_portal_) {
    OnWaylandDisplayInfoListUpdated();
  } else if (touch_fd_ >= 0) {
    UpdateX11TouchBounds();
  }

  if (last_display_index_ < 0 ||
      last_display_index_ >= static_cast<int>(display_info_list_.size())) {
    last_display_index_ = -1;
  }
}

int PlatformMouseController::Destroy() {
  ReleasePressedButtons();
  if (touch_fd_ >= 0) {
    ioctl(touch_fd_, UI_DEV_DESTROY);
    close(touch_fd_);
    touch_fd_ = -1;
  }
  touch_slots_ = 0;
  CleanupWaylandPortal();

  if (display_) {
    XCloseDisplay(display_);
    display_ = nullptr;
  }

  return 0;
}

unsigned PlatformMouseController::ReleasePressedButtons(unsigned mask) {
  mask &= kAllMouseButtons;
  const unsigned pressed = pressed_buttons_ & mask;
  for (unsigned i = 0; i < kMouseButtonCount; ++i) {
    const unsigned bit = 1u << i;
    if (!(pressed & bit)) continue;
    bool released = false;
    if (use_wayland_portal_) {
      Mouse up{};
      up.flag = kMouseButtonUps[i];
      released = SendWaylandMouseCommand(up, 0) == 0;
    } else if (display_) {
      released = XTestFakeButtonEvent(display_, kX11Buttons[i], False, CurrentTime) != 0;
      XFlush(display_);
    }
    if (released) pressed_buttons_ &= ~bit;
  }
  return mask & ~pressed_buttons_;
}

int PlatformMouseController::SendMouseCommand(RemoteAction remote_action,
                                             int display_index, uint64_t) {
  if (remote_action.type != ControlType::mouse) {
    return 0;
  }

  Mouse& mouse = remote_action.m;
  if (!ValidWheelSteps(mouse.s)) return -1;
  const int index = MouseButtonIndex(mouse.flag);
  const bool button = index >= 0;
  const bool down = button && !IsMouseButtonUp(mouse.flag);
  if (mouse.relative && mouse.flag == MouseFlag::move) {
    if (!std::isfinite(mouse.dx) || !std::isfinite(mouse.dy)) return -1;
    mouse.dx = std::clamp(mouse.dx, -kMaxRelativeMouseDelta, kMaxRelativeMouseDelta);
    mouse.dy = std::clamp(mouse.dy, -kMaxRelativeMouseDelta, kMaxRelativeMouseDelta);
    if (use_wayland_portal_) return SendWaylandMouseCommand(mouse, display_index);
    if (!display_ || !XTestFakeRelativeMotionEvent(
            display_, std::lround(mouse.dx), std::lround(mouse.dy), CurrentTime))
      return -1;
    XFlush(display_);
    return 0;
  }
  if (!mouse.relative && (mouse.flag == MouseFlag::move || button || remote_action.mouse_display >= 0)) {
    // Button packets carry their own position. Hover motion may be lost or
    // arrive on the other stream after the button.
    int result;
    if (use_wayland_portal_) {
      Mouse motion = mouse;
      motion.flag = MouseFlag::move;
      result = SendWaylandMouseCommand(motion, display_index, button);
    } else {
      result = PositionX11Pointer(mouse, display_index);
    }
    if (mouse.flag == MouseFlag::move || ((!button || down) && result != 0)) return result;
    // Always release an existing press, even if its display disappeared.
  }

  if (use_wayland_portal_) {
    const int result = SendWaylandMouseCommand(mouse, display_index);
    if (result != 0) return result;
  } else {
    if (!display_) return -1;
    if (button) {
      if (!XTestFakeButtonEvent(display_, kX11Buttons[index], down,
                                CurrentTime)) return -1;
      XFlush(display_);
    } else if (mouse.flag == MouseFlag::wheel_vertical) {
      if (mouse.s > 0) SimulateMouseWheel(4, mouse.s);
      if (mouse.s < 0) SimulateMouseWheel(5, -mouse.s);
    } else if (mouse.flag == MouseFlag::wheel_horizontal) {
      if (mouse.s > 0) SimulateMouseWheel(6, mouse.s);
      if (mouse.s < 0) SimulateMouseWheel(7, -mouse.s);
    }
  }

  if (button) {
    const unsigned bit = 1u << index;
    if (down) pressed_buttons_ |= bit;
    else pressed_buttons_ &= ~bit;
  }
  return 0;
}

void PlatformMouseController::OpenX11Touchscreen() {
  const int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) return;
  int opcode, event, error, major = 2, minor = 2;
  if (!XQueryExtension(display_, "XInputExtension", &opcode, &event, &error) ||
      XIQueryVersion(display_, &major, &minor) != Success ||
      major < 2 || (major == 2 && minor < 2)) {
    close(fd);
    return;
  }
  uinput_setup setup{};
  touch_device_name_ = "CrossDesk touchscreen " + std::to_string(getpid());
  std::strncpy(setup.name, touch_device_name_.c_str(), UINPUT_MAX_NAME_SIZE - 1);
  setup.id.bustype = BUS_VIRTUAL;
  auto axis = [fd](unsigned short code, int maximum) {
    uinput_abs_setup abs{};
    abs.code = code;
    abs.absinfo.maximum = maximum;
    return ioctl(fd, UI_SET_ABSBIT, code) == 0 && ioctl(fd, UI_ABS_SETUP, &abs) == 0;
  };
  if (ioctl(fd, UI_SET_EVBIT, EV_ABS) || ioctl(fd, UI_SET_EVBIT, EV_KEY) ||
      ioctl(fd, UI_SET_KEYBIT, BTN_TOUCH) || ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_DIRECT) ||
      !axis(ABS_MT_SLOT, 31) || !axis(ABS_MT_TRACKING_ID, 65535) ||
      !axis(ABS_MT_POSITION_X, 65535) || !axis(ABS_MT_POSITION_Y, 65535) ||
      !axis(ABS_X, 65535) || !axis(ABS_Y, 65535) ||
      ioctl(fd, UI_DEV_SETUP, &setup) || ioctl(fd, UI_DEV_CREATE)) {
    close(fd);
    return;
  }
  touch_fd_ = fd;
  UpdateX11TouchBounds();
}

void PlatformMouseController::UpdateX11TouchBounds() {
  XWindowAttributes root{};
  XGetWindowAttributes(display_, DefaultRootWindow(display_), &root);
  screen_width_ = root.width;
  screen_height_ = root.height;
}

bool PlatformMouseController::SupportsNativeTouch() const {
  if (use_wayland_portal_) return wayland_touch_granted_ && using_shared_wayland_session_;
  if (touch_fd_ < 0 || !display_) return false;
  // uinput creation can succeed before Xorg has attached the device, or
  // while another seat owns it. Advertise only an actual XInput touch device.
  int count = 0;
  auto* devices = XIQueryDevice(display_, XIAllDevices, &count);
  if (!devices) return false;
  bool attached = false;
  for (int i = 0; i < count && !attached; ++i) {
    if (!devices[i].enabled || devices[i].use != XISlavePointer ||
        !devices[i].name || devices[i].name != touch_device_name_) continue;
    for (int j = 0; j < devices[i].num_classes; ++j) {
      const auto* info = devices[i].classes[j];
      if (info->type == XITouchClass &&
          reinterpret_cast<const XITouchClassInfo*>(info)->mode == XIDirectTouch) attached = true;
    }
  }
  XIFreeDeviceInfo(devices);
  return attached;
}

bool PlatformMouseController::InjectTouch(const std::vector<TouchContact>& frame, const DisplayInfo& display) {
  if (use_wayland_portal_) return InjectWaylandTouch(frame, display);
  if (touch_fd_ < 0 || !display_) return false;
  const int width = screen_width_, height = screen_height_;
  if (width <= 1 || height <= 1) return false;
  std::vector<input_event> events;
  auto append = [&](unsigned short type, unsigned short code, int value) {
    events.push_back({{}, type, code, value});
  };
  const bool touching = std::any_of(frame.begin(), frame.end(), [](const auto& p) {
    return p.phase != TouchPhase::up && p.phase != TouchPhase::cancel;
  });
  append(EV_KEY, BTN_TOUCH, touching);
  bool primary = true;
  for (const auto& p : frame) {
    append(EV_ABS, ABS_MT_SLOT, p.id);
    if (p.phase == TouchPhase::up || p.phase == TouchPhase::cancel) {
      append(EV_ABS, ABS_MT_TRACKING_ID, -1);
      continue;
    }
    if (p.phase == TouchPhase::down) append(EV_ABS, ABS_MT_TRACKING_ID, p.id);
    const int x = std::lround(65535.0 * (display.left + p.x * (display.width - 1)) / (width - 1));
    const int y = std::lround(65535.0 * (display.top + p.y * (display.height - 1)) / (height - 1));
    append(EV_ABS, ABS_MT_POSITION_X, x);
    append(EV_ABS, ABS_MT_POSITION_Y, y);
    if (primary) { append(EV_ABS, ABS_X, x); append(EV_ABS, ABS_Y, y); primary = false; }
  }
  append(EV_SYN, SYN_REPORT, 0);
  const auto bytes = events.size() * sizeof(input_event);
  ssize_t sent;
  do { sent = write(touch_fd_, events.data(), bytes); } while (sent < 0 && errno == EINTR);
  return sent == static_cast<ssize_t>(bytes);
}

int PlatformMouseController::PositionX11Pointer(const Mouse& mouse, int display_index) {
  if (!display_ || display_index < 0 ||
      display_index >= static_cast<int>(display_info_list_.size())) return -1;
  const auto& display = display_info_list_[display_index];
  if (display.width <= 1 || display.height <= 1 ||
      !std::isfinite(mouse.x) || !std::isfinite(mouse.y)) return -2;
  const auto pixel = [](float value, int extent) {
    return std::min(static_cast<int>(std::clamp(value, 0.f, 1.f) * extent), extent - 1);
  };
  // XTest also updates consumers of raw motion, including SDL.
  if (!XTestFakeMotionEvent(display_, DefaultScreen(display_),
                            display.left + pixel(mouse.x, display.width),
                            display.top + pixel(mouse.y, display.height), CurrentTime)) return -1;
  XFlush(display_);
  return 0;
}

void PlatformMouseController::SimulateKeyDown(int kval) {
  if (!display_) {
    return;
  }
  XTestFakeKeyEvent(display_, kval, True, CurrentTime);
  XFlush(display_);
}

void PlatformMouseController::SimulateKeyUp(int kval) {
  if (!display_) {
    return;
  }
  XTestFakeKeyEvent(display_, kval, False, CurrentTime);
  XFlush(display_);
}

void PlatformMouseController::SimulateMouseWheel(int direction_button, int count) {
  if (!display_) {
    return;
  }

  for (int i = 0; i < count; ++i) {
    XTestFakeButtonEvent(display_, direction_button, True, CurrentTime);
    XTestFakeButtonEvent(display_, direction_button, False, CurrentTime);
  }
  XFlush(display_);
}

}  // namespace crossdesk
