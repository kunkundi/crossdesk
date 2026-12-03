#include <cmath>
#include <iostream>
#include <limits>

#include "features/input/input_transport.h"
#include "features/input/relative_pointer_motion.h"

namespace {
bool Expect(bool value, const char* message) {
  if (!value) std::cerr << message << '\n';
  return value;
}
}

int main() {
  using namespace crossdesk;
  bool ok = true;
  RelativePointerMotion motion;
  auto delta = motion.Update(12, -7, 100);
  ok &= Expect(delta && delta->first == 12 && delta->second == -7,
               "raw motion must preserve magnitude and direction");
  delta = motion.Update(5, -3, 200);
  ok &= Expect(delta && delta->first == 10 && delta->second == -6,
               "sensitivity must scale both axes");
  motion = {};
  for (int i = 0; i < 3; ++i)
    ok &= Expect(!motion.Update(1, -1, 25), "fractional motion must accumulate");
  delta = motion.Update(1, -1, 25);
  ok &= Expect(delta && delta->first == 1 && delta->second == -1,
               "slow movement must not disappear at low sensitivity");
  motion = {};
  float total_x = 0, total_y = 0;
  for (int i = 0; i < 100; ++i) {
    if (const auto step = motion.Update(1, -1, 10)) {
      total_x += step->first;
      total_y += step->second;
    }
  }
  ok &= Expect(total_x == 10 && total_y == -10,
               "integer percentages must not drift from repeated decimal rounding");
  motion = {};
  motion.Update(1, 0, 25);
  motion.Update(-1, 0, 25);
  ok &= Expect(!motion.Update(0, 0, 100), "opposite fractional motion must cancel");
  motion.Update(3, 0, 25);
  motion = {};
  ok &= Expect(!motion.Update(1, 0, 25), "a new drag must discard the previous remainder");
  ok &= Expect(!motion.Update(std::numeric_limits<float>::quiet_NaN(), 1, 100),
               "invalid samples must not poison subsequent movement");
  motion = {};
  delta = motion.Update(1000000, -1000000, 200);
  ok &= Expect(delta && delta->first == kMaxRelativeMouseDelta &&
                   delta->second == -kMaxRelativeMouseDelta,
               "deltas must respect host injection limits");

  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m.flag = MouseFlag::move;
  ok &= Expect(IsLossyPointerMove(action), "absolute hover should retain lossy transport");
  ok &= Expect(!IsLossyPointerMove(action, true),
               "game-mode hover must not overtake the last relative delta or button-up");
  action.m.relative = true;
  action.m.dx = -12;
  action.m.dy = 7;
  ok &= Expect(!IsLossyPointerMove(action), "relative movement must be ordered with buttons");
  RemoteAction parsed{};
  ok &= Expect(parsed.from_json(action.to_json()) && parsed.m.relative &&
                   parsed.m.dx == -12 && parsed.m.dy == 7,
               "relative movement must survive the wire round trip");
  for (const auto flag : {MouseFlag::middle_down, MouseFlag::middle_up,
                          MouseFlag::wheel_vertical}) {
    action.m.flag = flag;
    ok &= Expect(!IsLossyPointerMove(action), "relative buttons and wheel must be reliable");
    parsed = {};
    ok &= Expect(parsed.from_json(action.to_json()) && parsed.m.relative && parsed.m.flag == flag,
                 "button and wheel packets must retain position-free semantics");
  }
  action = {};
  action.type = ControlType::keyboard;
  ok &= Expect(!IsLossyPointerMove(action), "keyboard input must remain reliable");
  return ok ? 0 : 1;
}
