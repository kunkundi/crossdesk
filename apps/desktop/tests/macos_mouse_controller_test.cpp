#include <ApplicationServices/ApplicationServices.h>

#include <iostream>
#include <vector>

namespace {

struct PostedEvent {
  CGEventType type;
  int64_t button;
  int64_t marker;
  int64_t clicks;
  bool pressed;
};
std::vector<PostedEvent> events;

void RecordEvent(CGEventTapLocation, CGEventRef event) {
  events.push_back({CGEventGetType(event),
                    CGEventGetIntegerValueField(event, kCGMouseEventButtonNumber),
                    CGEventGetIntegerValueField(event, kCGEventSourceUserData),
                    CGEventGetIntegerValueField(event, kCGMouseEventClickState),
                    CGEventGetIntegerValueField(event, kCGMouseEventPressure) != 0});
}

}  // namespace

// Check real CoreGraphics events without sending any input to the desktop.
#define CGEventPost RecordEvent
#define _RD_LOG_H_
#define LOG_WARN(...) ((void)0)
#include "../src/platform/macos/input/mouse/mouse_controller.cpp"

int main() {
  using namespace crossdesk;
  PlatformMouseController controller;
  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m.relative = true;  // No display or screen recording permission needed.
  auto send = [&](MouseFlag flag) {
    action.m.flag = flag;
    return controller.SendMouseCommand(action, -1) == 0;
  };
  auto expect = [](CGEventType type, int button, int clicks = 0) {
    if (events.size() != 1 || events.back().type != type ||
        events.back().button != button || events.back().marker != kCrossDeskInjectedEvent ||
        (clicks && events.back().clicks != clicks) ||
        (type == kCGEventOtherMouseDown && !events.back().pressed) ||
        (type == kCGEventOtherMouseUp && events.back().pressed)) {
      std::cerr << "Expected one event of type " << type << " for button " << button << '\n';
      return false;
    }
    events.clear();
    return true;
  };

  const struct {
    MouseFlag down, up;
    int button;
    CGEventType press = kCGEventOtherMouseDown;
    CGEventType drag = kCGEventOtherMouseDragged;
    CGEventType release = kCGEventOtherMouseUp;
  } buttons[] = {
      {MouseFlag::left_down, MouseFlag::left_up, 0,
       kCGEventLeftMouseDown, kCGEventLeftMouseDragged, kCGEventLeftMouseUp},
      {MouseFlag::right_down, MouseFlag::right_up, 1,
       kCGEventRightMouseDown, kCGEventRightMouseDragged, kCGEventRightMouseUp},
      {MouseFlag::middle_down, MouseFlag::middle_up, 2},
      {MouseFlag::back_down, MouseFlag::back_up, 3},
      {MouseFlag::forward_down, MouseFlag::forward_up, 4},
      {MouseFlag::button6_down, MouseFlag::button6_up, 5},
  };
  for (const auto& b : buttons) {
    if (!send(b.down) || !expect(b.press, b.button, 1) ||
        !send(MouseFlag::move) || !expect(b.drag, b.button) ||
        !send(b.up) || !expect(b.release, b.button, 1) ||
        !send(MouseFlag::move) || !expect(kCGEventMouseMoved, 0)) return 1;
  }

  // Releasing one held button must not end another button's drag.
  if (!send(MouseFlag::button6_down) || !expect(kCGEventOtherMouseDown, 5) ||
      !send(MouseFlag::back_down) || !expect(kCGEventOtherMouseDown, 3) ||
      controller.ReleasePressedButtons(1u << 3) != (1u << 3) ||
      !expect(kCGEventOtherMouseUp, 3) ||
      !send(MouseFlag::move) || !expect(kCGEventOtherMouseDragged, 5) ||
      controller.Destroy() != 0 || !expect(kCGEventOtherMouseUp, 5) ||
      controller.ReleasePressedButtons() != kAllMouseButtons || !events.empty()) return 1;

  std::cout << "macOS mouse control: PASS\n";
  return 0;
}
