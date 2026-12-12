#include "features/input/f13_mouse_button.h"

#include <iostream>
#include <vector>

int main() {
  using namespace crossdesk;
  using Options = F13MouseButton::Options;
  constexpr Options enabled{true, false, true, true};
  constexpr int key = F13MouseButton::kKeyCode;
  F13MouseButton button;
  std::vector<MouseFlag> edges;
  bool ok = true;
  const auto expect = [&](bool value, const char* message) {
    if (!value) {
      std::cerr << message << '\n';
      ok = false;
    }
  };
  const auto send = [&](const RemoteAction& action) {
    expect(action.type == ControlType::mouse && action.m.relative &&
               action.mouse_display == -1 && action.m.dx == 0 && action.m.dy == 0,
           "Button 6 must use the current host pointer position");
    edges.push_back(action.m.flag);
  };

  for (const Options options : {Options{false, false, true, true},  // Disabled
                                Options{true, true, true, true},    // Group
                                Options{true, false, false, true},  // Legacy host
                                Options{true, false, true, false}}) {
    expect(!button.Forward(true, options, send), "F13 should remain a key");
    expect(!button.OmitFromHeartbeat(key), "Ordinary F13 missing from heartbeat");
    expect(!button.Forward(true, enabled, send), "Repeat changed an existing key press");
    expect(!button.Forward(false, enabled, send), "F13 release changed route");
  }
  expect(edges.empty(), "An unrequested mouse event was sent");

  expect(button.Forward(true, enabled, send), "Button press not captured");
  expect(button.OmitFromHeartbeat(key) && !button.OmitFromHeartbeat(0xA2),
         "Only the mapped F13 should be hidden from keyboard heartbeats");
  expect(button.Forward(true, enabled, send), "Repeat leaked to keyboard");
  expect(button.Forward(true, {}, send), "Repeat changed mouse route");
  // A forced release can arrive after the session has lost its capabilities.
  expect(button.Forward(false, {}, send), "Forced button release lost");
  expect(!button.OmitFromHeartbeat(key), "Mapping still held after release");
  expect(edges == std::vector<MouseFlag>{button6_down, button6_up},
         "Expected exactly one button press and release");
  return ok ? 0 : 1;
}
