#include "mouse_controller.h"

#include "interactive_desktop.h"

#include <Windows.h>
#include <dwmapi.h>
#include <oleacc.h>
#include <remote_action.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <thread>

#include "absolute_mouse_coordinates.h"
#include "rd_log.h"
#include "touch_input.h"
#include "windows_input_injector.h"
#include "windows_input_marker.h"
#include "windows_thread_dpi.h"

namespace crossdesk {

namespace {
// X buttons carry their identity in mouseData, which is also used by wheels.
void SetButtonInput(MOUSEINPUT& input, MouseFlag flag) {
  switch (flag) {
    case MouseFlag::left_down: input.dwFlags = MOUSEEVENTF_LEFTDOWN; break;
    case MouseFlag::left_up: input.dwFlags = MOUSEEVENTF_LEFTUP; break;
    case MouseFlag::right_down: input.dwFlags = MOUSEEVENTF_RIGHTDOWN; break;
    case MouseFlag::right_up: input.dwFlags = MOUSEEVENTF_RIGHTUP; break;
    case MouseFlag::middle_down: input.dwFlags = MOUSEEVENTF_MIDDLEDOWN; break;
    case MouseFlag::middle_up: input.dwFlags = MOUSEEVENTF_MIDDLEUP; break;
    case MouseFlag::back_down:
    case MouseFlag::back_up:
    case MouseFlag::forward_down:
    case MouseFlag::forward_up:
      input.dwFlags = IsMouseButtonUp(flag) ? MOUSEEVENTF_XUP : MOUSEEVENTF_XDOWN;
      input.mouseData = flag == MouseFlag::back_down || flag == MouseFlag::back_up
                            ? XBUTTON1 : XBUTTON2;
      break;
    default: break;
  }
}

const auto user32 = GetModuleHandleW(L"user32.dll");
const auto create_touch = reinterpret_cast<decltype(&CreateSyntheticPointerDevice)>(
    GetProcAddress(user32, "CreateSyntheticPointerDevice"));
const auto inject_touch = reinterpret_cast<decltype(&InjectSyntheticPointerInput)>(
    GetProcAddress(user32, "InjectSyntheticPointerInput"));
const auto destroy_touch = reinterpret_cast<decltype(&DestroySyntheticPointerDevice)>(
    GetProcAddress(user32, "DestroySyntheticPointerDevice"));

bool InjectPointers(HSYNTHETICPOINTERDEVICE device, POINTER_TYPE_INFO* pointers,
                    UINT32 count) {
  if (pointers[0].type == PT_TOUCH) {
    const LONG radius = TouchContactRadius(GetSystemMetrics(SM_CXICON));
    for (UINT32 i = 0; i < count; ++i)
      SetTouchContactArea(pointers[i].touchInfo, radius);
  }
  if (inject_touch(device, pointers, count)) return true;
  const auto error = GetLastError();
  LOG_WARN("Windows pointer injection failed: contacts={}, flags={}, error={}",
           count, pointers[0].pointerInfo.pointerFlags, error);
  SetLastError(error);
  return false;
}

enum class WindowTarget { client, caption_button, drag_handle };

WindowTarget WindowTargetAt(HWND window, POINT point) {
  if (!window) return WindowTarget::client;
  // WindowFromPoint can return a child surface (a browser render widget, for
  // example) that covers the window's custom caption. The top-level window
  // still owns the hit test for its caption and resize border, so ask it.
  const HWND root = GetAncestor(window, GA_ROOT);
  const HWND top = root ? root : window;
  // Only consider the actual non-client point. Never expand the close
  // button into the client area, or wait indefinitely for a stalled app.
  DWORD_PTR hit = 0;
  if (!SendMessageTimeoutW(top, WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y),
                           SMTO_ABORTIFHUNG | SMTO_BLOCK, 20, &hit))
    return WindowTarget::client;
  if (hit == HTMINBUTTON || hit == HTMAXBUTTON || hit == HTCLOSE)
    return WindowTarget::caption_button;
  if (hit == HTCAPTION) {
    // DefWindowProc can report HTCAPTION over DWM's minimize/maximize buttons.
    RECT outer{}, buttons{};
    if (GetWindowRect(top, &outer) &&
        SUCCEEDED(DwmGetWindowAttribute(top, DWMWA_CAPTION_BUTTON_BOUNDS,
                                        &buttons, sizeof(buttons))) &&
        PtInRect(&buttons, {point.x - outer.left, point.y - outer.top}))
      return WindowTarget::caption_button;
    return WindowTarget::drag_handle;
  }
  if ((hit >= HTLEFT && hit <= HTBOTTOMRIGHT) || hit == HTHSCROLL || hit == HTVSCROLL)
    return WindowTarget::drag_handle;
  wchar_t name[64]{};
  if (!GetClassNameW(window, name, 64) || IsTouchWindow(window, nullptr))
    return WindowTarget::client;
  if (IsMouseDragControl(name)) return WindowTarget::drag_handle;
  // Modern Explorer file lists use DirectUI inside the shell folder view.
  if (wcscmp(name, L"DirectUIHWND") == 0) {
    for (HWND parent = GetAncestor(window, GA_PARENT); parent;
         parent = GetAncestor(parent, GA_PARENT)) {
      if (GetClassNameW(parent, name, 64) && wcscmp(name, L"SHELLDLL_DefView") == 0)
        return WindowTarget::drag_handle;
    }
  }
  return WindowTarget::client;
}

HWND DesktopIconList(HWND list) {
  if (!list) return nullptr;
  wchar_t name[32]{};
  if (!GetClassNameW(list, name, 32)) return nullptr;
  if (wcscmp(name, L"SHELLDLL_DefView") == 0) {
    list = FindWindowExW(list, nullptr, L"SysListView32", nullptr);
    if (!list || !IsWindowVisible(list)) return nullptr;
  } else if (wcscmp(name, L"SysListView32") ||
             !GetClassNameW(GetParent(list), name, 32) || wcscmp(name, L"SHELLDLL_DefView")) {
    return nullptr;
  }
  const HWND shell = GetShellWindow();
  DWORD shell_pid = 0, list_pid = 0;
  GetWindowThreadProcessId(shell, &shell_pid);
  GetWindowThreadProcessId(list, &list_pid);
  if (!shell_pid || shell_pid != list_pid) return nullptr;
  const HWND root = GetAncestor(list, GA_ROOT);
  if (root != shell && (!GetClassNameW(root, name, 32) || wcscmp(name, L"WorkerW")))
    return nullptr;
  return list;
}

SIZE FingerDragThreshold(bool tap_target) {
  const int slop = tap_target ? GetSystemMetrics(SM_CXICON) / 2 : 0;
  return {std::max(slop, GetSystemMetrics(SM_CXDRAG)),
          std::max(slop, GetSystemMetrics(SM_CYDRAG))};
}

// A phone may display a 4K desktop in a few hundred points. Even taps on
// the same icon can then be farther apart than Windows' double-tap radius.
std::optional<POINT> DesktopIconTarget(HWND window, POINT point, const POINT* previous) {
  const HWND list = DesktopIconList(window);
  if (!list) return {};
  const auto apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE) return {};
  Microsoft::WRL::ComPtr<IAccessible> items;
  std::optional<POINT> target;
  if (SUCCEEDED(AccessibleObjectFromWindow(list, OBJID_CLIENT, IID_PPV_ARGS(&items)))) {
    auto icon_at = [&](POINT pixel) {
      VARIANT child{};
      LONG id = -1;  // A failed hit test is not confirmed empty space.
      if (items->accHitTest(pixel.x, pixel.y, &child) == S_OK && child.vt == VT_I4)
        id = child.lVal;
      VariantClear(&child);
      return id;
    };
    const LONG icon = icon_at(point);
    if (icon > CHILDID_SELF) target = point;
    if (previous && DesktopIconList(WindowFromPoint(*previous)) == list &&
        ShouldSnapDesktopTap(icon, icon_at(*previous), point, *previous,
                             FingerDragThreshold(true)))
      target = *previous;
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
    const HWND window = WindowFromPoint(raw);
    const auto icon = DesktopIconTarget(window, raw, previous);
    const POINT target = icon.value_or(raw);
    // Keep drawing surfaces and the start of a selection marquee precise.
    TapTarget tap = TapTarget::none;
    HWND hold_window = nullptr;
    bool custom_caption = false;
    if (icon) {
      tap = TapTarget::desktop_icon;
      hold_window = DesktopIconList(window);
    } else {
      const auto kind = WindowTargetAt(window, raw);
      if (kind == WindowTarget::caption_button) {
        tap = TapTarget::caption_button;
        // Windows feeds touch on a standard caption straight into the
        // system button. A custom caption (Electron, Avalonia) sits under
        // a render child, and its touch never reaches the button; click it
        // with the mouse instead.
        const HWND root = GetAncestor(window, GA_ROOT);
        custom_caption = root && root != window;
      }
      if (kind == WindowTarget::drag_handle) hold_window = window;
    }
    const SIZE threshold = FingerDragThreshold(tap != TapTarget::none);
    last_tap_.reset();
    finger_ = FingerStroke{raw, target, target, threshold, tap, hold_window, now};
    finger_->caption_window = custom_caption ? GetAncestor(window, GA_ROOT) : nullptr;
  }
  // A remaining finger after a pinch keeps its original native stream.
  if (!finger_) return InjectPointers(device, &pointer, 1);
  auto& stroke = *finger_;
  if (stroke.caption_window) {
    if (!WithinTouchThreshold(raw, stroke.down, stroke.drag_threshold))
      stroke.dragging = true;
    if (phase == TouchPhase::up) {
      if (!stroke.dragging) {
        const int virtual_left = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int virtual_top = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int virtual_width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        const int virtual_height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        if (virtual_width > 0 && virtual_height > 0) {
          INPUT click[3]{};
          for (auto& item : click) {
            item.type = INPUT_MOUSE;
            item.mi.dwExtraInfo = kInjectedMouseInputMarker;
          }
          click[0].mi.dx = NormalizeAbsoluteMouseCoordinate(
              stroke.down.x, virtual_left, virtual_width);
          click[0].mi.dy = NormalizeAbsoluteMouseCoordinate(
              stroke.down.y, virtual_top, virtual_height);
          click[0].mi.dwFlags =
              MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
          click[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
          click[2].mi.dwFlags = MOUSEEVENTF_LEFTUP;
          for (const auto& item : click) SendInputOnUserDesktop(item);
        }
      }
      finger_.reset();
    }
    return true;
  }
  if (!WithinTouchThreshold(raw, stroke.down, stroke.drag_threshold))
    stroke.dragging = true;
  if (stroke.dragging && stroke.hold_window) {
    const auto drag = ClassifyTouchDrag(raw, stroke.down,
                                        TouchContactRadius(GetSystemMetrics(SM_CXICON)),
                                        now - stroke.down_time);
    const HWND window = stroke.hold_window;
    if (drag != TouchDragStart::pending) stroke.hold_window = nullptr;
    // Windows can promote a stationary finger to a right-button drag. Only
    // restart once movement confirms a drag, never on a stationary long tap.
    // Retiring the device avoids delivering a right-button up to Explorer.
    const auto same_window = [&] {
      HWND current = WindowFromPoint(stroke.target);
      if (stroke.tap_target == TapTarget::desktop_icon) current = DesktopIconList(current);
      return current == window;
    };
    if (drag == TouchDragStart::after_hold && same_window()) {
      destroy_touch(device);
      device = create_touch(PT_TOUCH, kMaxTouchContacts, POINTER_FEEDBACK_DEFAULT);
      touch_device_ = device;
      if (!device) return false;
      auto start = pointer;
      auto& down = start.touchInfo.pointerInfo;
      down.ptPixelLocation = {stroke.target.x - virtual_origin.x,
                              stroke.target.y - virtual_origin.y};
      down.pointerFlags = POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
      if (!InjectPointers(device, &start, 1)) return false;
      stroke.last = stroke.target;
    }
  }
  const POINT position = stroke.tap_target != TapTarget::none && !stroke.dragging
                             ? stroke.target : raw;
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
    if (stroke.tap_target == TapTarget::desktop_icon && !stroke.dragging &&
        now - stroke.down_time <= tap_time)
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
  return ReleasePressedButtons() == kAllMouseButtons ? 0 : -1;
}

unsigned PlatformMouseController::ReleasePressedButtons(unsigned mask) {
  mask &= kAllMouseButtons;
  const unsigned pressed = pressed_buttons_.load() & mask;
  if (!pressed) return mask;
  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dwExtraInfo = kInjectedMouseInputMarker;
  for (unsigned i = 0; i < kMouseButtonCount; ++i) {
    const unsigned bit = 1u << i;
    if (!(pressed & bit)) continue;
    SetButtonInput(input.mi, kMouseButtonUps[i]);
    if (SendInputOnUserDesktop(input) == 1) {
      pressed_buttons_.fetch_and(~bit);
    } else {
      LOG_WARN("Release remote mouse button failed, button={}, error={}", i, GetLastError());
    }
  }
  return mask & ~pressed_buttons_.load();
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
    ip.mi.dx = MouseDisplayCoordinate(remote_action.m.x, display.left, display.width);
    ip.mi.dy = MouseDisplayCoordinate(remote_action.m.y, display.top, display.height);
  }

  const auto flag = remote_action.m.flag;
  const int button = MouseButtonIndex(flag);
  if (button >= 0) {
    SetButtonInput(ip.mi, flag);
  } else if (flag == MouseFlag::wheel_vertical || flag == MouseFlag::wheel_horizontal) {
    ip.mi.dwFlags = flag == MouseFlag::wheel_vertical ? MOUSEEVENTF_WHEEL : MOUSEEVENTF_HWHEEL;
    ip.mi.mouseData = remote_action.m.wheel_delta != 0
                          ? static_cast<DWORD>(remote_action.m.wheel_delta)
                          : static_cast<DWORD>(remote_action.m.s) * WHEEL_DELTA;
  } else if (flag != MouseFlag::move) {
    return -1;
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
    // SetCursorPos cannot carry dwExtraInfo through the privacy mouse hook.
    ip.mi.dx = NormalizeAbsoluteMouseCoordinate(ip.mi.dx, virtual_left, virtual_width);
    ip.mi.dy = NormalizeAbsoluteMouseCoordinate(ip.mi.dy, virtual_top, virtual_height);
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
  if (button >= 0) {
    const unsigned bit = 1u << button;
    if (IsMouseButtonUp(flag)) pressed_buttons_.fetch_and(~bit);
    else pressed_buttons_.fetch_or(bit);
  }

  return 0;
}
}  // namespace crossdesk
