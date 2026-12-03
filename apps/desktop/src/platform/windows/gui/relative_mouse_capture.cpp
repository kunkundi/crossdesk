#include "relative_mouse_capture.h"

#include <commctrl.h>

#include <utility>
#include <algorithm>
#include <limits>
#include <vector>

namespace crossdesk {
namespace {
constexpr UINT_PTR kRelativeMouseSubclass = 0x43524d;

bool RegisteredMouse(RAWINPUTDEVICE& mouse) {
  UINT count = 0;
  if (GetRegisteredRawInputDevices(nullptr, &count, sizeof(mouse)) != 0) return false;
  std::vector<RAWINPUTDEVICE> devices(count);
  if (!count || GetRegisteredRawInputDevices(devices.data(), &count, sizeof(mouse)) == UINT(-1))
    return false;
  for (const auto& device : devices) {
    if (device.usUsagePage == 1 && device.usUsage == 2) {
      mouse = device;
      return true;
    }
  }
  return false;
}
}  // namespace

RelativeMouseCapture::~RelativeMouseCapture() { Stop(); }

bool RelativeMouseCapture::Start(HWND window,
    std::function<void(LONG, LONG)> motion, std::function<void()> cancel) {
  Stop();
  if (!window || GetForegroundWindow() != window) return false;
  POINT position{};
  if (!GetCursorPos(&position) || !GetClipCursor(&previous_clip_)) return false;
  const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
  const int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
  const RECT desktop{left, top, left + GetSystemMetrics(SM_CXVIRTUALSCREEN),
                     top + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
  restore_unclipped_ = EqualRect(&previous_clip_, &desktop) != FALSE;
  had_previous_device_ = RegisteredMouse(previous_device_);
  if (!SetWindowSubclass(window, WindowProc, kRelativeMouseSubclass,
                         reinterpret_cast<DWORD_PTR>(this))) return false;
  RAWINPUTDEVICE device{1, 2, 0, window};
  if (!RegisterRawInputDevices(&device, 1, sizeof(device))) {
    const auto error = GetLastError();
    RemoveWindowSubclass(window, WindowProc, kRelativeMouseSubclass);
    SetLastError(error);
    return false;
  }
  window_ = window;
  pending_x_ = pending_y_ = 0;
  motion_ = std::move(motion);
  cancel_ = std::move(cancel);
  capture_clip_ = {position.x, position.y, position.x + 1, position.y + 1};
  if (!ClipCursor(&capture_clip_)) {
    const auto error = GetLastError();
    Stop();
    SetLastError(error);
    return false;
  }
  SetCursor(nullptr);
  return true;
}

void RelativeMouseCapture::Stop() {
  if (!window_) return;
  const auto window = std::exchange(window_, nullptr);
  RemoveWindowSubclass(window, WindowProc, kRelativeMouseSubclass);
  // Raw-input registration is process-wide. Restore the backend's original
  // registration unless another target or registration mode has taken over.
  RAWINPUTDEVICE current{};
  if (RegisteredMouse(current) && current.hwndTarget == window && current.dwFlags == 0) {
    RAWINPUTDEVICE remove{1, 2, RIDEV_REMOVE, nullptr};
    RegisterRawInputDevices(&remove, 1, sizeof(remove));
    if (had_previous_device_)
      RegisterRawInputDevices(&previous_device_, 1, sizeof(previous_device_));
  }
  RECT clip{};
  if (GetClipCursor(&clip) && EqualRect(&clip, &capture_clip_))
    ClipCursor(restore_unclipped_ ? nullptr : &previous_clip_);
  if (GetForegroundWindow() == window) SetCursor(LoadCursorW(nullptr, IDC_ARROW));
  motion_ = {};
  cancel_ = {};
  pending_x_ = pending_y_ = 0;
}

void RelativeMouseCapture::Flush() {
  if (!Active() || GetForegroundWindow() != window_) return;
  const auto x = std::exchange(pending_x_, int64_t{0});
  const auto y = std::exchange(pending_y_, int64_t{0});
  auto motion = motion_;
  if (motion && (x || y)) motion(static_cast<LONG>(x), static_cast<LONG>(y));
}

LRESULT CALLBACK RelativeMouseCapture::WindowProc(HWND window, UINT message,
    WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR data) {
  auto* self = reinterpret_cast<RelativeMouseCapture*>(data);
  if (message == WM_INPUT && self->Active() && GetForegroundWindow() == window) {
    RAWINPUT input{};
    UINT size = sizeof(input);
    const auto bytes = GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT,
                                       &input, &size, sizeof(RAWINPUTHEADER));
    if (bytes != UINT(-1) && bytes >= sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE) &&
        input.header.dwType == RIM_TYPEMOUSE &&
        !(input.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) &&
        (input.data.mouse.lLastX || input.data.mouse.lLastY)) {
      // Batch high-polling-rate mice once per UI tick without discarding any
      // displacement. Sending every raw sample can flood the reliable stream.
      const auto accumulate = [](int64_t value, LONG delta) {
        return std::clamp<int64_t>(value + delta,
            (std::numeric_limits<LONG>::min)(), (std::numeric_limits<LONG>::max)());
      };
      self->pending_x_ = accumulate(self->pending_x_, input.data.mouse.lLastX);
      self->pending_y_ = accumulate(self->pending_y_, input.data.mouse.lLastY);
    }
    // Foreground WM_INPUT must reach DefWindowProc for system cleanup.
  } else if (message == WM_SETCURSOR && self->Active()) {
    SetCursor(nullptr);
    return TRUE;
  } else if (message == WM_KILLFOCUS || message == WM_CANCELMODE ||
             message == WM_SIZE || message == WM_MOVE ||
             message == WM_DPICHANGED || message == WM_DISPLAYCHANGE || message == WM_NCDESTROY) {
    auto cancel = self->cancel_;
    if (cancel) cancel();  // Release remote buttons before ending relative mode.
    self->Stop();
  }
  return DefSubclassProc(window, message, wparam, lparam);
}

}  // namespace crossdesk
