#include "captured_keyboard_queue.h"

#include <iostream>

namespace {

using crossdesk::CapturedKeyboardQueue;
using crossdesk::DisplayCycleShortcut;
using crossdesk::NextStreamDisplaySlot;
constexpr int kF8 = DisplayCycleShortcut::kKey;
constexpr int kRightCtrl = 0xA3;
constexpr int kLeftShift = 0xA0;
constexpr int kLeftAlt = 0xA4;

bool Expect(bool condition, const char* message) {
  if (!condition) std::cerr << message << '\n';
  return condition;
}

bool TestCycleOrder() {
  const std::vector<int> tabs{0, 2, 4};
  const auto attached = [](int) { return false; };
  const auto detached = [](int slot) { return slot == 2; };
  return Expect(NextStreamDisplaySlot(tabs, 0, attached) == 2, "next visible tab") &&
         Expect(NextStreamDisplaySlot(tabs, 4, attached) == 0, "wrap to first tab") &&
         Expect(NextStreamDisplaySlot(tabs, 0, detached) == 4, "skip newly detached tab") &&
         Expect(!NextStreamDisplaySlot({0, 2}, 0, detached), "one attached display") &&
         Expect(!NextStreamDisplaySlot(tabs, 2, detached), "active display detached") &&
         Expect(!NextStreamDisplaySlot({}, 0, attached), "no displays") &&
         Expect(!NextStreamDisplaySlot(tabs, 3, attached), "no active tab");
}

bool TestCapturedKeys() {
  CapturedKeyboardQueue queue;
  queue.Push({kRightCtrl, true});
  queue.Push({kLeftShift, true});
  queue.Push({kF8, true});
  queue.Push({kF8, true});
  queue.Push({'A', true});
  queue.Push({kRightCtrl, false});
  queue.Push({kF8, false});
  queue.Push({'A', false});
  queue.Push({kLeftShift, false});
  const auto batch = queue.Drain();

  DisplayCycleShortcut shortcut;
  int cycles = 0;
  const auto request = [&] { ++cycles; return true; };
  std::vector<std::pair<int, bool>> forwarded;
  for (const auto& event : batch.events) {
    const auto& key = event.key;
    if (key.key_code == kF8 && shortcut.Handle(key.is_down, event.display_cycle_chord, request))
      continue;
    forwarded.emplace_back(key.key_code, key.is_down);
  }
  const std::vector<std::pair<int, bool>> expected{
      {kRightCtrl, true}, {kLeftShift, true}, {'A', true}, {kRightCtrl, false},
      {'A', false}, {kLeftShift, false}};
  bool ok = Expect(cycles == 1, "hold F8 to request one display switch");
  ok &= Expect(forwarded == expected, "preserve other presses and releases");

  queue.Push({kF8, true});
  queue.Push({kRightCtrl, true});
  queue.Push({kLeftShift, true});
  queue.Push({kF8, true});
  queue.Push({kF8, false});
  queue.Push({kLeftAlt, true});
  queue.Push({kF8, true});
  for (const auto& event : queue.Drain().events)
    ok &= Expect(!event.display_cycle_chord, "leave bare F8, repeats and extra modifiers alone");

  const auto unavailable = [] { return false; };
  ok &= Expect(!shortcut.Handle(true, true, unavailable) &&
               !shortcut.Handle(false, false, unavailable), "forward both edges when unavailable");

  shortcut.Handle(true, true, request);
  crossdesk::PressedKeys pressed{{{kF8, false}, {kF8}}, {{kRightCtrl, false}, {kRightCtrl}}};
  shortcut.Reconcile(pressed);
  ok &= Expect(pressed.size() == 1 && pressed.count({kRightCtrl, false}),
               "queue recovery does not send the consumed key");
  ok &= Expect(shortcut.Handle(false, false, request), "recover local key ownership until its release");
  return ok;
}

}  // namespace

int main() {
  const bool cycle_ok = TestCycleOrder();
  const bool keys_ok = TestCapturedKeys();
  if (cycle_ok && keys_ok) std::cout << "Display cycle shortcut: PASS\n";
  return cycle_ok && keys_ok ? 0 : 1;
}
