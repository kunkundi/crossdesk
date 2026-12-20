#include "mouse_controller.h"

#include "interactive_desktop.h"

#include <Windows.h>
#include <oleacc.h>
#include <remote_action.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <thread>

#include "absolute_mouse_coordinates.h"
#include "rd_log.h"
#include "touch_mouse_promotion.h"
#include "windows_input_injector.h"
#include "windows_input_marker.h"
#include "windows_thread_dpi.h"

namespace crossdesk {

namespace {
constexpr unsigned kLeftButton = 1u << MouseButtonIndex(MouseFlag::left_down);
constexpr auto kDragFrame = std::chrono::milliseconds(16);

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

bool InjectPointers(HSYNTHETICPOINTERDEVICE device, const POINTER_TYPE_INFO* pointers,
                    UINT32 count, POINT virtual_origin) {
  const bool touch = pointers[0].type == PT_TOUCH;
  const auto& info = touch ? pointers[0].touchInfo.pointerInfo
                           : pointers[0].penInfo.pointerInfo;
  // Publish the final, icon-adjusted coordinates before injection: Windows
  // may call the privacy hook before InjectSyntheticPointerInput returns.
  if (count == 1 && !(info.pointerFlags & POINTER_FLAG_CANCELED))
    touch_mouse_promotion.Record(info, virtual_origin, GetTickCount64());
  else
    touch_mouse_promotion.Cancel();
  if (inject_touch(device, pointers, count)) return true;
  const auto error = GetLastError();
  touch_mouse_promotion.Cancel();
  LOG_WARN("Windows pointer injection failed: contacts={}, flags={}, error={}",
           count, info.pointerFlags, error);
  SetLastError(error);
  return false;
}

bool BelongsToShell(HWND window) {
  DWORD shell_pid = 0, pid = 0;
  GetWindowThreadProcessId(GetShellWindow(), &shell_pid);
  GetWindowThreadProcessId(window, &pid);
  return shell_pid && shell_pid == pid;
}

POINT VirtualDesktopOrigin() {
  return {GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN)};
}

bool SetAbsoluteMove(MOUSEINPUT& input, POINT point, POINT origin) {
  const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
  const int height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  if (width <= 0 || height <= 0) return false;
  input.dx = NormalizeAbsoluteMouseCoordinate(point.x, origin.x, width);
  input.dy = NormalizeAbsoluteMouseCoordinate(point.y, origin.y, height);
  input.dwFlags |= MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
  return true;
}

bool IsAnyMouseButtonDown() {
  for (int key : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2}) {
    if (GetAsyncKeyState(key) < 0) return true;
  }
  return false;
}

bool IsCaption(HWND hit, POINT point) {
  // Ask the actual target, including custom frames. Never guess from the
  // window bounds or let an unresponsive app stall the input worker.
  if (point.x != static_cast<SHORT>(point.x) || point.y != static_cast<SHORT>(point.y))
    return false;
  DWORD_PTR result = 0;
  return SendMessageTimeoutW(hit, WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y),
                             SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT,
                             30, &result) && result == HTCAPTION;
}

bool MoveTouchMouse(POINT point, POINT origin, DWORD flags = 0) {
  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dwExtraInfo = kInjectedMouseInputMarker;
  input.mi.dwFlags = flags;
  return SetAbsoluteMove(input.mi, point, origin) && SendInputOnUserDesktop(input) == 1;
}

// Desktop tools such as PecoFence read GetCursorPos on the raw button-down
// report, before Windows has moved the cursor for the promoted touch.
void PositionDesktopTouchCursor(HWND hit, POINT point, POINT origin) {
  const HWND root = GetAncestor(hit, GA_ROOT);
  wchar_t name[32]{};
  if (!root || !GetClassNameW(root, name, 32) ||
      (wcscmp(name, L"Progman") && wcscmp(name, L"WorkerW")) ||
      !BelongsToShell(root)) return;
  POINT cursor{};
  if (!GetCursorPos(&cursor) || (cursor.x == point.x && cursor.y == point.y)) return;
  // SetCursorPos cannot carry the marker through the privacy mouse hook.
  // A failed move must still leave the native contact intact.
  MoveTouchMouse(point, origin);
}

// A phone may display a 4K desktop in a few hundred points. Even taps on
// the same icon can then be farther apart than Windows' double-tap radius.
std::optional<POINT> DesktopIconTarget(HWND list, POINT point, const POINT* previous) {
  wchar_t name[32]{};
  if (!list || !GetClassNameW(list, name, 32) || wcscmp(name, L"SysListView32") ||
      !GetClassNameW(GetParent(list), name, 32) || wcscmp(name, L"SHELLDLL_DefView") ||
      !BelongsToShell(list))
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

bool PlatformMouseController::ReleaseCaptionDrag() {
  return !finger_ || finger_->route != FingerRoute::caption ||
         ReleasePressedButtons(kLeftButton) == kLeftButton;
}

bool PlatformMouseController::UpdateCaptionDrag(POINT point, TouchPhase phase,
                                                POINT virtual_origin) {
  auto& stroke = *finger_;
  if (stroke.route == FingerRoute::caption && (pressed_buttons_.load() & kLeftButton) &&
      stroke.dragging && (point.x != stroke.last.x || point.y != stroke.last.y)) {
    if (!MoveTouchMouse(point, virtual_origin)) {
      ReleaseCaptionDrag();  // Session cleanup retries an unsuccessful release.
      return false;
    }
    stroke.last = point;
    stroke.last_move = Clock::now();
  }
  if (phase == TouchPhase::up) {
    // The lift packet can contain the only move. Give the window's move
    // loop one frame to process it before releasing the button.
    if (stroke.route == FingerRoute::caption && stroke.dragging)
      std::this_thread::sleep_until(stroke.last_move + kDragFrame);
    if (!ReleaseCaptionDrag()) return false;
    finger_.reset();
  }
  return true;
}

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
    const HWND hit = WindowFromPoint(raw);
    const auto icon = DesktopIconTarget(hit, raw, previous);
    const POINT target = icon.value_or(raw);
    // Scale finger jitter with Windows' icon metric. Only shell icons get
    // this dead zone; drawing surfaces and the start of a marquee stay exact.
    const int icon_slop = icon ? GetSystemMetrics(SM_CXICON) / 2 : 0;
    const SIZE threshold{std::max(icon_slop, GetSystemMetrics(SM_CXDRAG)),
                         std::max(icon_slop, GetSystemMetrics(SM_CYDRAG))};
    last_tap_.reset();
    finger_ = FingerStroke{raw, target, target, threshold,
                           icon ? FingerRoute::desktop_icon : FingerRoute::native, now};
    if (hit && !icon && !pressed_buttons_.load() && !IsAnyMouseButtonDown()) {
      // Choose one route at contact down, before Windows can turn a long
      // press into a context menu. Buttons and resize borders stay native.
      if (IsCaption(hit, raw) && MoveTouchMouse(raw, virtual_origin, MOUSEEVENTF_LEFTDOWN)) {
        pressed_buttons_.fetch_or(kLeftButton);
        finger_->route = FingerRoute::caption;
        return true;
      }
      PositionDesktopTouchCursor(hit, raw, virtual_origin);
    }
  }
  // A remaining finger after a pinch keeps its original native stream.
  if (!finger_) return InjectPointers(device, &pointer, 1, virtual_origin);
  auto& stroke = *finger_;
  if (std::abs(raw.x - stroke.down.x) > stroke.drag_threshold.cx ||
      std::abs(raw.y - stroke.down.y) > stroke.drag_threshold.cy)
    stroke.dragging = true;
  if (stroke.UsesMouse()) return UpdateCaptionDrag(raw, phase, virtual_origin);
  const bool icon = stroke.route == FingerRoute::desktop_icon;
  const POINT position = icon && !stroke.dragging ? stroke.target : raw;
  info.ptPixelLocation = {position.x - virtual_origin.x, position.y - virtual_origin.y};
  const bool changed = position.x != stroke.last.x || position.y != stroke.last.y;
  if (phase == TouchPhase::up && stroke.dragging) {
    // A final move can arrive only in the lift packet. Explorer must see
    // the drag position for one input frame before the contact disappears.
    if (changed) {
      auto move = pointer;
      move.touchInfo.pointerInfo.pointerFlags =
          POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
      if (!InjectPointers(device, &move, 1, virtual_origin)) return false;
      stroke.last_move = Clock::now();
    }
    std::this_thread::sleep_until(stroke.last_move + kDragFrame);
  }
  if (!InjectPointers(device, &pointer, 1, virtual_origin)) return false;
  if (phase == TouchPhase::move && changed) stroke.last_move = Clock::now();
  stroke.last = position;
  if (phase == TouchPhase::up) {
    if (icon && !stroke.dragging && now - stroke.down_time <= tap_time)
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
    if (!ReleaseCaptionDrag()) return false;
    finger_.reset();
    ClearTouchTapHistory();
    if (device) destroy_touch(static_cast<HSYNTHETICPOINTERDEVICE>(device));
    device = nullptr;
    return cancel_all;
  }
  if (!device) device = create_touch(type, pen ? 1 : kMaxTouchContacts, POINTER_FEEDBACK_DEFAULT);
  if (!device) return false;
  ScopedWindowsPhysicalCoordinates dpi;
  const POINT virtual_origin = VirtualDesktopOrigin();
  const int left = display.left - virtual_origin.x;
  const int top = display.top - virtual_origin.y;
  // A second finger switches the whole gesture to native touch. Windows
  // hasn't seen a DOWN for the first finger, so restart only live contacts.
  const bool restart = !pen && frame.size() > 1 && finger_ && finger_->UsesMouse();
  if (restart && !ReleaseCaptionDrag()) return false;
  POINTER_TYPE_INFO pointers[kMaxTouchContacts]{};
  UINT32 count = 0;
  for (const auto& p : frame) {
    if (restart && (p.phase == TouchPhase::up || p.phase == TouchPhase::cancel)) continue;
    auto& pointer = pointers[count++];
    pointer.type = type;
    auto& info = pen ? pointer.penInfo.pointerInfo : pointer.touchInfo.pointerInfo;
    info.pointerType = type;
    if (pen) {
      auto& data = pointer.penInfo;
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
    switch (restart ? TouchPhase::down : p.phase) {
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
  return !count || InjectPointers(handle, pointers, count, virtual_origin);
}

PlatformMouseController::PlatformMouseController() {}

PlatformMouseController::~PlatformMouseController() { Destroy(); }

void PlatformMouseController::ClearTouchTapHistory() {
  last_tap_.reset();
  touch_mouse_promotion.Cancel();
}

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
  ClearTouchTapHistory();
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
  if (remote_action.type != ControlType::mouse) return 0;
  if (!std::isfinite(remote_action.m.x) || !std::isfinite(remote_action.m.y))
    return -1;
  ip.type = INPUT_MOUSE;
  POINT position{};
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
    const auto bounds = GetWindowsInputDisplayBounds(display);
    if (!bounds) return -1;
    position.x = MouseDisplayCoordinate(remote_action.m.x, bounds->left,
                                        bounds->right - bounds->left);
    position.y = MouseDisplayCoordinate(remote_action.m.y, bounds->top,
                                        bounds->bottom - bounds->top);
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

  ScopedWindowsPhysicalCoordinates physical_coordinates;
  if (!remote_action.m.relative &&
      !SetAbsoluteMove(ip.mi, position, VirtualDesktopOrigin())) {
    LOG_WARN("Remote mouse skipped: invalid virtual desktop geometry");
    return -1;
  }
  ip.mi.dwExtraInfo = kInjectedMouseInputMarker;
  // Reliable transport can deliver a short tap's two edges together. Only
  // extend a requested click, never a normal mouse or cleanup release.
  if (flag == MouseFlag::left_up && remote_action.mouse_click_compatibility &&
      (pressed_buttons_.load() & 1u)) {
    std::this_thread::sleep_until(left_down_time_ + std::chrono::milliseconds(32));
  }
  const UINT sent = SendInputOnUserDesktop(ip);
  if (sent != 1) {
    const DWORD error = GetLastError();
    LOG_WARN("SendInput failed for mouse x={}, y={}, wheel={}, flag={}, err={}",
             ip.mi.dx, ip.mi.dy, remote_action.m.s,
             static_cast<int>(remote_action.m.flag), error);
    SetLastError(error);
    return -1;
  }
  if (flag == MouseFlag::left_down) left_down_time_ = Clock::now();
  // An explicit mouse command now owns the button. Consume the remaining finger
  // frames without moving the cursor or releasing the new press.
  if ((flag == MouseFlag::left_down || flag == MouseFlag::left_up) &&
      finger_ && finger_->route == FingerRoute::caption)
    finger_->route = FingerRoute::interrupted_caption;
  if (button >= 0) {
    const unsigned bit = 1u << button;
    if (IsMouseButtonUp(flag)) pressed_buttons_.fetch_and(~bit);
    else pressed_buttons_.fetch_or(bit);
  }

  return 0;
}
}  // namespace crossdesk
