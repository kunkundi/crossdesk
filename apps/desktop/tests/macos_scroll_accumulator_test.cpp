#include "scroll_accumulator.h"

#include <chrono>
#include <iostream>
#include <limits>

using namespace crossdesk;
using namespace std::chrono_literals;

int main() {
  using Mode = ScrollAccumulator::Mode;
  const auto mac = ScrollAccumulator::SelectMode(false, false, HostPlatform::MacOS);
  const auto trackpad = ScrollAccumulator::SelectMode(true, false, HostPlatform::MacOS);
  const auto precise = ScrollAccumulator::SelectMode(true, true, HostPlatform::Windows);
  if (mac != Mode::MacLines || trackpad != Mode::Legacy || precise != Mode::Precise)
    return 1;
  for (auto host : {HostPlatform::Windows, HostPlatform::Linux, HostPlatform::Unknown})
    if (ScrollAccumulator::SelectMode(false, true, host) != Mode::Legacy) return 1;

  ScrollAccumulator scroll;
  const auto start = ScrollAccumulator::Clock::time_point{};
  bool ok = true;
  auto expect = [&](const char* name, int actual, int expected) {
    if (actual != expected) {
      std::cerr << name << ": expected " << expected << ", got " << actual << '\n';
      ok = false;
    }
  };
  auto lines = [&](float delta, int ms, int gain = 100, bool vertical = true) {
    return scroll.Consume(vertical, delta, gain, start + std::chrono::milliseconds(ms), mac);
  };

  expect("first event", lines(180, 0), 3);
  expect("accelerated event", lines(240, 10), 4);
  expect("reverse", lines(-120, 20), -2);
  expect("after pause", lines(-180, 220), -3);
  expect("horizontal", lines(120, 230, 100, false), 2);
  scroll = {};
  for (int ms : {0, 10, 20}) expect("single line", lines(60, ms), 1);
  expect("fraction", lines(90, 30), 1);
  expect("carry fraction", lines(90, 40), 2);
  expect("short first tick", lines(6, 240), 1);
  expect("half gain", lines(60, 250, 50), 0);
  expect("isolated click", lines(60, 500, 50), 1);
  expect("high gain", lines(180, 510, 300), 9);
  expect("non-finite", lines(std::numeric_limits<float>::infinity(), 520), 0);
  expect("bounded", lines(std::numeric_limits<float>::max(), 530, 500), kMaxWheelSteps);
  expect("no excess carried", lines(60, 540, 500), 5);

  scroll = {};
  expect("mouse remainder", lines(90, 0), 1);
  expect("trackpad start", scroll.Consume(true, 6, 100, start + 10ms, trackpad), 1);
  expect("trackpad accumulation", scroll.Consume(true, 30, 100, start + 20ms, trackpad), 0);
  expect("trackpad cap", scroll.Consume(true, 180, 100, start + 30ms, trackpad), 1);
  expect("back to mouse", lines(90, 40), 1);
  expect("precise Windows", scroll.Consume(true, 6, 100, start + 50ms, precise), 12);
  return ok ? 0 : 1;
}
