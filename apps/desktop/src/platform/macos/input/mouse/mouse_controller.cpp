#include "mouse_controller.h"
#include "../mac_injected_event.h"
#include "../macos_modifier_keys.h"

#include <remote_action.h>

#include <ApplicationServices/ApplicationServices.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>

#include "rd_log.h"

namespace crossdesk {
namespace {

constexpr auto kDoubleClickInterval = std::chrono::milliseconds(500);
constexpr int kDoubleClickMaxDistance = 8;
constexpr int kMaxClickState = 3;

void SetPointerModifierFlags(CGEventRef event, CGEventFlags flags) {
  constexpr CGEventFlags mask = [] {
    CGEventFlags result = 0;
    for (const auto& pair : kMacModifierPairs)
      result |= pair.aggregate | pair.sides[0].mask | pair.sides[1].mask;
    return result;
  }();
  // Keep unrelated source flags, including Caps Lock and non-coalesced motion.
  CGEventSetFlags(event, (CGEventGetFlags(event) & ~mask) | (flags & mask));
}

bool IsWithinClickDistance(int x1, int y1, int x2, int y2) {
  return std::abs(x1 - x2) <= kDoubleClickMaxDistance &&
         std::abs(y1 - y2) <= kDoubleClickMaxDistance;
}

void SetClickState(CGEventRef event, int click_state) {
  if (!event) {
    return;
  }

  CGEventSetIntegerValueField(
      event, kCGMouseEventClickState,
      std::max(1, std::min(click_state, kMaxClickState)));
}

bool AbsoluteMouseLocation(const Mouse& mouse, const std::vector<DisplayInfo>& displays,
                           int display_index, CGPoint& point) {
  if (display_index < 0 ||
      display_index >= static_cast<int>(displays.size())) {
    LOG_WARN("Mouse command skipped, invalid display_index={}, displays={}",
             display_index, displays.size());
    return false;
  }

  const DisplayInfo& display_info = displays[display_index];
  if (!display_info.handle || display_info.width <= 0 || display_info.height <= 0) return false;
  // A physical removal can precede both the capture callback and the UI tick.
  const auto id = static_cast<CGDirectDisplayID>(reinterpret_cast<uintptr_t>(display_info.handle));
  const CGRect bounds = CGDisplayBounds(id);
  if (CGRectIsEmpty(bounds)) return false;

  const double normalized_x =
      std::clamp(static_cast<double>(mouse.x), 0.0, 1.0);
  const double normalized_y =
      std::clamp(static_cast<double>(mouse.y), 0.0, 1.0);
  // CGEvent serialization can round the double immediately below max back
  // onto the adjacent display. Clamp only the last logical point so interior
  // positions retain their subpixel precision when the client zooms in.
  const double left = CGRectGetMinX(bounds), top = CGRectGetMinY(bounds);
  const double max_x = std::max(left, CGRectGetMaxX(bounds) - 1.0);
  const double max_y = std::max(top, CGRectGetMaxY(bounds) - 1.0);
  const double mouse_pos_x = std::clamp(left + normalized_x * bounds.size.width, left, max_x);
  const double mouse_pos_y = std::clamp(top + normalized_y * bounds.size.height, top, max_y);
  point = CGPointMake(mouse_pos_x, mouse_pos_y);
  return true;
}

}  // namespace

PlatformMouseController::PlatformMouseController() {}

PlatformMouseController::~PlatformMouseController() {}

int PlatformMouseController::Init(std::vector<DisplayInfo> display_info_list) {
  display_info_list_ = display_info_list;

  return 0;
}

int PlatformMouseController::Destroy() {
  return ReleasePressedButtons() == 7 ? 0 : -1;
}

unsigned PlatformMouseController::ReleasePressedButtons(unsigned mask) {
  const unsigned requested = mask;
  mask &= 7;
  const unsigned pressed = pressed_buttons_ & mask;
  if (!pressed) return requested & ~pressed_buttons_;
  const auto cursor = CGEventCreate(nullptr);
  if (!cursor) return (requested & ~7u) | (mask & ~pressed);
  const auto point = CGEventGetLocation(cursor);
  CFRelease(cursor);
  const CGEventType types[] = {kCGEventLeftMouseUp, kCGEventRightMouseUp,
                               kCGEventOtherMouseUp};
  const CGMouseButton buttons[] = {kCGMouseButtonLeft, kCGMouseButtonRight,
                                   kCGMouseButtonCenter};
  for (unsigned i = 0; i < 3; ++i) {
    const unsigned bit = 1u << i;
    if (!(pressed & bit)) continue;
    const auto event = CGEventCreateMouseEvent(nullptr, types[i], point, buttons[i]);
    if (!event) continue;
    SetPointerModifierFlags(event, 0);
    CGEventSetIntegerValueField(event, kCGEventSourceUserData, kCrossDeskInjectedEvent);
    CGEventPost(kCGHIDEventTap, event);
    CFRelease(event);
    pressed_buttons_ &= ~bit;
    if (i == 0) { left_dragging_ = false; left_click_tracker_ = {}; }
    if (i == 1) { right_dragging_ = false; right_click_tracker_ = {}; }
    if (i == 2) middle_click_tracker_ = {};
  }
  return (requested & ~7u) | (mask & ~pressed_buttons_);
}

void PlatformMouseController::UpdateDisplayInfoList(
    const std::vector<DisplayInfo>& display_info_list) {
  if (!display_info_list.empty()) {
    display_info_list_ = display_info_list;
  }
}

int PlatformMouseController::BeginClick(ClickTracker& tracker, int x, int y) {
  const auto now = std::chrono::steady_clock::now();
  const bool continues_previous_click =
      tracker.has_last_down &&
      now - tracker.last_down_time <= kDoubleClickInterval &&
      IsWithinClickDistance(tracker.last_down_x, tracker.last_down_y, x, y);

  tracker.click_state = continues_previous_click
                            ? std::min(tracker.click_state + 1, kMaxClickState)
                            : 1;
  tracker.active_click_state = tracker.click_state;
  tracker.has_last_down = true;
  tracker.last_down_time = now;
  tracker.last_down_x = x;
  tracker.last_down_y = y;

  return tracker.active_click_state;
}

int PlatformMouseController::EndClick(ClickTracker& tracker, int x, int y) {
  const int click_state = tracker.active_click_state;
  if (!IsWithinClickDistance(tracker.last_down_x, tracker.last_down_y, x, y)) {
    tracker.has_last_down = false;
    tracker.click_state = 0;
    tracker.active_click_state = 1;
  }

  return click_state;
}

int PlatformMouseController::SendMouseCommand(RemoteAction remote_action,
                                             int display_index,
                                             uint64_t modifier_flags) {
  if (remote_action.type != ControlType::mouse) {
    return 0;
  }

  const Mouse& mouse = remote_action.m;
  CGPoint mouse_point{};
  long dx = 0, dy = 0;
  if (mouse.relative) {
    const auto cursor = CGEventCreate(nullptr);
    if (!cursor) return -1;
    mouse_point = CGEventGetLocation(cursor);
    CFRelease(cursor);
    if (mouse.flag == MouseFlag::move) {
      if (!std::isfinite(mouse.dx) || !std::isfinite(mouse.dy)) return -1;
      dx = std::lround(std::clamp(mouse.dx, -kMaxRelativeMouseDelta, kMaxRelativeMouseDelta));
      dy = std::lround(std::clamp(mouse.dy, -kMaxRelativeMouseDelta, kMaxRelativeMouseDelta));
      mouse_point.x += dx;
      mouse_point.y += dy;
    }
  } else if (!AbsoluteMouseLocation(mouse, display_info_list_, display_index, mouse_point)) {
    return -1;
  }
  const int tracked_mouse_pos_x = static_cast<int>(std::lround(mouse_point.x));
  const int tracked_mouse_pos_y = static_cast<int>(std::lround(mouse_point.y));

  CGEventRef mouse_event = nullptr;
  CGEventType mouse_type;
  CGMouseButton mouse_button;
  int click_state = 1;

  switch (remote_action.m.flag) {
    case MouseFlag::left_down:
      mouse_type = kCGEventLeftMouseDown;
      click_state = BeginClick(left_click_tracker_, tracked_mouse_pos_x,
                               tracked_mouse_pos_y);
      mouse_event = CGEventCreateMouseEvent(NULL, mouse_type, mouse_point,
                                            kCGMouseButtonLeft);
      SetClickState(mouse_event, click_state);
      break;
    case MouseFlag::left_up:
      mouse_type = kCGEventLeftMouseUp;
      click_state = EndClick(left_click_tracker_, tracked_mouse_pos_x,
                             tracked_mouse_pos_y);
      mouse_event = CGEventCreateMouseEvent(NULL, mouse_type, mouse_point,
                                            kCGMouseButtonLeft);
      SetClickState(mouse_event, click_state);
      break;
    case MouseFlag::right_down:
      mouse_type = kCGEventRightMouseDown;
      click_state = BeginClick(right_click_tracker_, tracked_mouse_pos_x,
                               tracked_mouse_pos_y);
      mouse_event = CGEventCreateMouseEvent(NULL, mouse_type, mouse_point,
                                            kCGMouseButtonRight);
      SetClickState(mouse_event, click_state);
      break;
    case MouseFlag::right_up:
      mouse_type = kCGEventRightMouseUp;
      click_state = EndClick(right_click_tracker_, tracked_mouse_pos_x,
                             tracked_mouse_pos_y);
      mouse_event = CGEventCreateMouseEvent(NULL, mouse_type, mouse_point,
                                            kCGMouseButtonRight);
      SetClickState(mouse_event, click_state);
      break;
    case MouseFlag::middle_down:
      mouse_type = kCGEventOtherMouseDown;
      click_state = BeginClick(middle_click_tracker_, tracked_mouse_pos_x,
                               tracked_mouse_pos_y);
      mouse_event = CGEventCreateMouseEvent(NULL, mouse_type, mouse_point,
                                            kCGMouseButtonCenter);
      SetClickState(mouse_event, click_state);
      break;
    case MouseFlag::middle_up:
      mouse_type = kCGEventOtherMouseUp;
      click_state = EndClick(middle_click_tracker_, tracked_mouse_pos_x,
                             tracked_mouse_pos_y);
      mouse_event = CGEventCreateMouseEvent(NULL, mouse_type, mouse_point,
                                            kCGMouseButtonCenter);
      SetClickState(mouse_event, click_state);
      break;
    case MouseFlag::wheel_vertical:
    case MouseFlag::wheel_horizontal: {
      const auto source = CGEventSourceCreate(kCGEventSourceStateHIDSystemState);
      if (!source) return -1;
      // Inherit the marker so scroll smoothers can retag copies of this event.
      CGEventSourceSetUserData(source, kCrossDeskInjectedEvent);
      const bool vertical = mouse.flag == MouseFlag::wheel_vertical;
      mouse_event = CGEventCreateScrollWheelEvent(source, kCGScrollEventUnitLine, 2,
                                                  vertical ? mouse.s : 0, vertical ? 0 : mouse.s);
      if (mouse_event && remote_action.mouse_display >= 0) CGEventSetLocation(mouse_event, mouse_point);
      CFRelease(source);
      break;
    }
    default:
      if (left_dragging_) {
        mouse_type = kCGEventLeftMouseDragged;
        mouse_button = kCGMouseButtonLeft;
      } else if (right_dragging_) {
        mouse_type = kCGEventRightMouseDragged;
        mouse_button = kCGMouseButtonRight;
      } else if (pressed_buttons_ & 4) {
        mouse_type = kCGEventOtherMouseDragged;
        mouse_button = kCGMouseButtonCenter;
      } else {
        mouse_type = kCGEventMouseMoved;
        mouse_button = kCGMouseButtonLeft;
      }

      mouse_event =
          CGEventCreateMouseEvent(NULL, mouse_type, mouse_point, mouse_button);
      break;
  }

  if (mouse_event) {
    SetPointerModifierFlags(mouse_event, modifier_flags);
    if (mouse.relative && mouse.flag == MouseFlag::move) {
      // A game can pin the cursor while consuming the unbounded motion fields.
      CGEventSetIntegerValueField(mouse_event, kCGMouseEventDeltaX, dx);
      CGEventSetIntegerValueField(mouse_event, kCGMouseEventDeltaY, dy);
    }
    if (CGEventGetType(mouse_event) != kCGEventScrollWheel) {
      CGEventSetIntegerValueField(mouse_event, kCGEventSourceUserData,
                                  kCrossDeskInjectedEvent);
    }
    CGEventPost(kCGHIDEventTap, mouse_event);
    CFRelease(mouse_event);
    const int flag = static_cast<int>(remote_action.m.flag);
    if (flag >= 1 && flag <= 6) {
      const unsigned bit = 1u << ((flag - 1) / 2);
      if (flag & 1) pressed_buttons_ |= bit;
      else pressed_buttons_ &= ~bit;
      left_dragging_ = (pressed_buttons_ & 1) != 0;
      right_dragging_ = (pressed_buttons_ & 2) != 0;
    }
  } else {
    return -1;
  }

  return 0;
}
}  // namespace crossdesk
