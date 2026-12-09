#include "mouse_controller.h"

#include "interactive_desktop.h"

#include <Windows.h>
#include <oleacc.h>
#include <remote_action.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <thread>

#include "rd_log.h"
#include "windows_input_injector.h"
#include "windows_input_marker.h"
#include "windows_thread_dpi.h"

namespace crossdesk {

namespace {
const auto user32 = GetModuleHandleW(L"user32.dll");
const auto create_touch = reinterpret_cast<decltype(&CreateSyntheticPointerDevice)>(
    GetProcAddress(user32, "CreateSyntheticPointerDevice"));
const auto inject_touch = reinterpret_cast<decltype(&InjectSyntheticPointerInput)>(
    GetProcAddress(user32, "InjectSyntheticPointerInput"));
const auto destroy_touch = reinterpret_cast<decltype(&DestroySyntheticPointerDevice)>(
    GetProcAddress(user32, "DestroySyntheticPointerDevice"));

bool InjectPointers(HSYNTHETICPOINTERDEVICE device, const POINTER_TYPE_INFO* pointers,
                    UINT32 count) {
  if (inject_touch(device, pointers, count)) return true;
  const auto error = GetLastError();
  LOG_WARN("Windows pointer injection failed: contacts={}, flags={}, error={}",
           count, pointers[0].pointerInfo.pointerFlags, error);
  SetLastError(error);
  return false;
}

// A phone may display a 4K desktop in a few hundred points. Even taps on
// the same icon can then be farther apart than Windows' double-tap radius.
std::optional<POINT> DesktopIconTarget(POINT point, const POINT* previous) {
  const HWND list = WindowFromPoint(point);
  if (!list) return {};
  const HWND shell = GetShellWindow();
  DWORD shell_pid = 0, list_pid = 0;
  GetWindowThreadProcessId(shell, &shell_pid);
  GetWindowThreadProcessId(list, &list_pid);
  if (!shell_pid || shell_pid != list_pid) return {};
  wchar_t name[32]{};
  if (!GetClassNameW(list, name, 32) || wcscmp(name, L"SysListView32") ||
      !GetClassNameW(GetParent(list), name, 32) || wcscmp(name, L"SHELLDLL_DefView"))
    return {};
  const auto apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE) return {};
  Microsoft::WRL::ComPtr<IAccessible> items;
  std::optional<POINT> target;
  if (SUCCEEDED(AccessibleObjectFromWindow(list, OBJID_CLIENT, IID_PPV_ARGS(&items)))) {
    auto icon_at = [&](POINT pixel) {
      VARIANT child{};
      LONG id = CHILDID_SELF;
      if (SUCCEEDED(items->accHitTest(pixel.x, pixel.y, &child)) && child.vt == VT_I4)
        id = child.lVal;
      VariantClear(&child);
      return id;
    };
    const LONG icon = icon_at(point);
    if (icon > CHILDID_SELF) {
      target = point;
      if (previous && WindowFromPoint(*previous) == list && icon_at(*previous) == icon)
        target = *previous;
    }
  }
  items.Reset();
  if (SUCCEEDED(apartment)) CoUninitialize();
  return target;
}
}  // namespace

bool PlatformMouseController::InjectSingleFinger(HSYNTHETICPOINTERDEVICE device,
                                                 POINTER_TYPE_INFO& pointer,
                                                 TouchPhase phase, POINT virtual_origin) {
  auto& info = pointer.touchInfo.pointerInfo;
  const POINT raw{info.ptPixelLocation.x + virtual_origin.x,
                  info.ptPixelLocation.y + virtual_origin.y};
  const auto now = Clock::now();
  const auto tap_time = std::chrono::milliseconds(GetDoubleClickTime());
  if (phase == TouchPhase::down) {
    const POINT* previous = last_tap_ && now - last_tap_->time <= tap_time
                                ? &last_tap_->position : nullptr;
    const auto icon = DesktopIconTarget(raw, previous);
    const POINT target = icon.value_or(raw);
    // Scale finger jitter with Windows' icon metric. Only shell icons get
    // this dead zone; drawing surfaces and the start of a marquee stay exact.
    const int icon_slop = icon ? GetSystemMetrics(SM_CXICON) / 2 : 0;
    const SIZE threshold{std::max(icon_slop, GetSystemMetrics(SM_CXDRAG)),
                         std::max(icon_slop, GetSystemMetrics(SM_CYDRAG))};
    last_tap_.reset();
    finger_ = FingerStroke{raw, target, target, threshold, icon.has_value(), now};
  }
  // A remaining finger after a pinch keeps its original native stream.
  if (!finger_) return InjectPointers(device, &pointer, 1);
  auto& stroke = *finger_;
  if (std::abs(raw.x - stroke.down.x) > stroke.drag_threshold.cx ||
      std::abs(raw.y - stroke.down.y) > stroke.drag_threshold.cy)
    stroke.dragging = true;
  const POINT position = stroke.desktop_icon && !stroke.dragging ? stroke.target : raw;
  info.ptPixelLocation = {position.x - virtual_origin.x, position.y - virtual_origin.y};
  const bool changed = position.x != stroke.last.x || position.y != stroke.last.y;
  if (phase == TouchPhase::up && stroke.dragging) {
    // A final move can arrive only in the lift packet. Explorer must see
    // the drag position for one input frame before the contact disappears.
    if (changed) {
      auto move = pointer;
      move.touchInfo.pointerInfo.pointerFlags =
          POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
      if (!InjectPointers(device, &move, 1)) return false;
      stroke.last_move = Clock::now();
    }
    std::this_thread::sleep_until(stroke.last_move + std::chrono::milliseconds(16));
  }
  if (!InjectPointers(device, &pointer, 1)) return false;
  if (phase == TouchPhase::move && changed) stroke.last_move = Clock::now();
  stroke.last = position;
  if (phase == TouchPhase::up) {
    if (stroke.desktop_icon && !stroke.dragging && now - stroke.down_time <= tap_time)
      last_tap_ = DesktopTap{stroke.target, now};
    finger_.reset();
  }
  return true;
}

bool PlatformMouseController::SupportsNativeTouch() const {
  return create_touch && inject_touch && destroy_touch && IsCurrentSessionUserDesktopActive();
}

bool PlatformMouseController::InjectTouch(const std::vector<TouchContact>& frame,
                                          const DisplayInfo& display) {
  if (!destroy_touch || frame.empty() || frame.size() > kMaxTouchContacts) return false;
  const bool pen = frame.front().pen.has_value();
  if (pen && frame.size() != 1) return false;
  const auto type = pen ? PT_PEN : PT_TOUCH;
  auto& device = pen ? pen_device_ : touch_device_;
  const bool cancel_all = std::all_of(frame.begin(), frame.end(),
      [](const TouchContact& p) { return p.phase == TouchPhase::cancel; });
  if (cancel_all || !SupportsNativeTouch()) {
    finger_.reset();
    last_tap_.reset();
    if (device) destroy_touch(static_cast<HSYNTHETICPOINTERDEVICE>(device));
    device = nullptr;
    return cancel_all;
  }
  if (!device) device = create_touch(type, pen ? 1 : kMaxTouchContacts, POINTER_FEEDBACK_DEFAULT);
  if (!device) return false;
  ScopedWindowsPhysicalCoordinates dpi;
  const POINT virtual_origin{GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN)};
  const int left = display.left - virtual_origin.x;
  const int top = display.top - virtual_origin.y;
  POINTER_TYPE_INFO pointers[kMaxTouchContacts]{};
  for (size_t i = 0; i < frame.size(); ++i) {
    const auto& p = frame[i];
    pointers[i].type = type;
    auto& info = pen ? pointers[i].penInfo.pointerInfo : pointers[i].touchInfo.pointerInfo;
    info.pointerType = type;
    if (pen) {
      auto& data = pointers[i].penInfo;
      data.penMask = PEN_MASK_PRESSURE | PEN_MASK_TILT_X | PEN_MASK_TILT_Y;
      data.pressure = static_cast<UINT32>(std::lround(p.pen->pressure * 1024));
      data.tiltX = p.pen->tilt_x;
      data.tiltY = p.pen->tilt_y;
      if (p.pen->flags & pen_barrel) data.penFlags |= PEN_FLAG_BARREL;
      if (p.pen->flags & pen_eraser) data.penFlags |= PEN_FLAG_INVERTED | PEN_FLAG_ERASER;
    }
    info.pointerId = p.id + 1;
    info.ptPixelLocation = {left + LONG(std::lround(p.x * (display.width - 1))),
                            top + LONG(std::lround(p.y * (display.height - 1)))};
    switch (p.phase) {
      case TouchPhase::down: info.pointerFlags = POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT; break;
      case TouchPhase::stationary:
      case TouchPhase::move: info.pointerFlags = POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT; break;
      case TouchPhase::up: info.pointerFlags = POINTER_FLAG_UP; break;
      case TouchPhase::cancel: info.pointerFlags = POINTER_FLAG_UP | POINTER_FLAG_CANCELED; break;
    }
  }
  const auto handle = static_cast<HSYNTHETICPOINTERDEVICE>(device);
  if (!pen && frame.size() == 1)
    return InjectSingleFinger(handle, pointers[0], frame.front().phase, virtual_origin);
  finger_.reset();
  last_tap_.reset();
  return InjectPointers(handle, pointers, static_cast<UINT32>(frame.size()));
}

PlatformMouseController::PlatformMouseController() {}

PlatformMouseController::~PlatformMouseController() { Destroy(); }

int PlatformMouseController::Init(std::vector<DisplayInfo> display_info_list) {
  std::lock_guard<std::mutex> lock(display_info_mutex_);
  display_info_list_ = display_info_list;

  return 0;
}

void PlatformMouseController::UpdateDisplayInfoList(
    const std::vector<DisplayInfo>& display_info_list) {
  if (display_info_list.empty()) return;
  std::lock_guard<std::mutex> lock(display_info_mutex_);
  if (std::equal(display_info_list.begin(), display_info_list.end(),
                 display_info_list_.begin(), display_info_list_.end(),
                 [](const auto& a, const auto& b) {
                   return a.handle == b.handle && a.left == b.left &&
                          a.top == b.top && a.width == b.width &&
                          a.height == b.height;
                 })) return;
  display_info_list_ = display_info_list;
  LOG_INFO("Windows mouse display geometry updated: displays={}",
           display_info_list_.size());
}

int PlatformMouseController::Destroy() {
  finger_.reset();
  last_tap_.reset();
  if (touch_device_) destroy_touch(static_cast<HSYNTHETICPOINTERDEVICE>(touch_device_));
  touch_device_ = nullptr;
  if (pen_device_) destroy_touch(static_cast<HSYNTHETICPOINTERDEVICE>(pen_device_));
  pen_device_ = nullptr;
  return ReleasePressedButtons() == 7 ? 0 : -1;
}

unsigned PlatformMouseController::ReleasePressedButtons(unsigned mask) {
  mask &= 7;
  const unsigned pressed = pressed_buttons_.load() & mask;
  if (!pressed) return mask;
  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dwExtraInfo = kInjectedMouseInputMarker;
  if (pressed & 1) input.mi.dwFlags |= MOUSEEVENTF_LEFTUP;
  if (pressed & 2) input.mi.dwFlags |= MOUSEEVENTF_RIGHTUP;
  if (pressed & 4) input.mi.dwFlags |= MOUSEEVENTF_MIDDLEUP;
  if (SendInputOnUserDesktop(input) != 1) {
    LOG_WARN("Release remote mouse buttons failed, error={}", GetLastError());
    return mask & ~pressed;
  }
  pressed_buttons_.fetch_and(~pressed);
  return mask;
}

int PlatformMouseController::SendMouseCommand(RemoteAction remote_action,
                                              int display_index, uint64_t) {
  last_tap_.reset();
  std::unique_lock<std::mutex> geometry_lock(display_info_mutex_);
  if (display_index < 0 ||
      display_index >= static_cast<int>(display_info_list_.size()) ||
      display_info_list_[display_index].width <= 0 ||
      display_info_list_[display_index].height <= 0) {
    LOG_WARN("Mouse command skipped, invalid display_index={}, displays={}",
             display_index, display_info_list_.size());
    return -1;
  }

  const auto display = display_info_list_[display_index];
  geometry_lock.unlock();

  INPUT ip = {0};
  ScopedWindowsPhysicalCoordinates physical_coordinates;

  if (remote_action.type != ControlType::mouse) return 0;
  if (!std::isfinite(remote_action.m.x) || !std::isfinite(remote_action.m.y))
    return -1;
  ip.type = INPUT_MOUSE;
  if (remote_action.m.relative) {
    // Position-free packet: only the displacement applies, the pointer is never warped.
    if (!std::isfinite(remote_action.m.dx) || !std::isfinite(remote_action.m.dy))
      return -1;
    if (remote_action.m.flag == MouseFlag::move) {
      ip.mi.dx = static_cast<LONG>(std::lround(std::clamp(
          remote_action.m.dx, -kMaxRelativeMouseDelta, kMaxRelativeMouseDelta)));
      ip.mi.dy = static_cast<LONG>(std::lround(std::clamp(
          remote_action.m.dy, -kMaxRelativeMouseDelta, kMaxRelativeMouseDelta)));
      ip.mi.dwFlags = MOUSEEVENTF_MOVE;
    }
  } else {
    ip.mi.dx = (LONG)(std::clamp(remote_action.m.x, 0.0f, 1.0f) *
                      (display.width - 1)) + display.left;
    ip.mi.dy = (LONG)(std::clamp(remote_action.m.y, 0.0f, 1.0f) *
                      (display.height - 1)) + display.top;
  }

  switch (remote_action.m.flag) {
    case MouseFlag::left_down:
      ip.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
      break;
    case MouseFlag::left_up:
      ip.mi.dwFlags = MOUSEEVENTF_LEFTUP;
      break;
    case MouseFlag::right_down:
      ip.mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
      break;
    case MouseFlag::right_up:
      ip.mi.dwFlags = MOUSEEVENTF_RIGHTUP;
      break;
    case MouseFlag::middle_down:
      ip.mi.dwFlags = MOUSEEVENTF_MIDDLEDOWN;
      break;
    case MouseFlag::middle_up:
      ip.mi.dwFlags = MOUSEEVENTF_MIDDLEUP;
      break;
    case MouseFlag::wheel_vertical:
    case MouseFlag::wheel_horizontal:
      ip.mi.dwFlags = remote_action.m.flag == MouseFlag::wheel_vertical
                          ? MOUSEEVENTF_WHEEL : MOUSEEVENTF_HWHEEL;
      ip.mi.mouseData = remote_action.m.wheel_delta != 0
                            ? static_cast<DWORD>(remote_action.m.wheel_delta)
                            : static_cast<DWORD>(remote_action.m.s) * WHEEL_DELTA;
      break;
    default:
      break;
  }

  if (!remote_action.m.relative) {
    const int virtual_left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int virtual_top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int virtual_width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int virtual_height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (virtual_width <= 0 || virtual_height <= 0) {
      LOG_WARN("Remote mouse skipped: invalid virtual desktop geometry");
      return -1;
    }
    // Pixel centres in the virtual desktop, including negative monitor origins.
    // SetCursorPos cannot carry dwExtraInfo through the privacy mouse hook.
    const int virtual_width_range = (std::max)(1, virtual_width - 1);
    const int virtual_height_range = (std::max)(1, virtual_height - 1);
    ip.mi.dx = static_cast<LONG>(std::clamp<int64_t>(
        (static_cast<int64_t>(ip.mi.dx - virtual_left) * 65535 +
            virtual_width_range / 2) /
            virtual_width_range,
        0, 65535));
    ip.mi.dy = static_cast<LONG>(std::clamp<int64_t>(
        (static_cast<int64_t>(ip.mi.dy - virtual_top) * 65535 +
            virtual_height_range / 2) /
            virtual_height_range,
        0, 65535));
    ip.mi.dwFlags |=
        MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
  }
  ip.mi.dwExtraInfo = kInjectedMouseInputMarker;
  const UINT sent = SendInputOnUserDesktop(ip);
  if (sent != 1) {
    const DWORD error = GetLastError();
    LOG_WARN("SendInput failed for mouse x={}, y={}, wheel={}, flag={}, err={}",
             ip.mi.dx, ip.mi.dy, remote_action.m.s,
             static_cast<int>(remote_action.m.flag), error);
    SetLastError(error);
    return -1;
  }
  if (ip.mi.dwFlags & MOUSEEVENTF_LEFTDOWN) pressed_buttons_.fetch_or(1);
  if (ip.mi.dwFlags & MOUSEEVENTF_RIGHTDOWN) pressed_buttons_.fetch_or(2);
  if (ip.mi.dwFlags & MOUSEEVENTF_MIDDLEDOWN) pressed_buttons_.fetch_or(4);
  if (ip.mi.dwFlags & MOUSEEVENTF_LEFTUP) pressed_buttons_.fetch_and(~1u);
  if (ip.mi.dwFlags & MOUSEEVENTF_RIGHTUP) pressed_buttons_.fetch_and(~2u);
  if (ip.mi.dwFlags & MOUSEEVENTF_MIDDLEUP) pressed_buttons_.fetch_and(~4u);

  return 0;
}
}  // namespace crossdesk
