#include "shortcut_relay.h"

#include <cstdlib>
#include <iostream>

namespace {
using namespace crossdesk;

void Check(bool ok, const char* reason) {
  if (ok) return;
  std::cerr << reason << '\n';
  std::exit(1);
}

constexpr int ctrl = 0xA3, alt = 0xA4, win = 0x5B, shift = 0xA0;
// Exercise Windows bindings even on a Mac test runner.
constexpr auto bindings = [] {
  auto result = shortcuts::kDefaults;
  result[shortcuts::ReleaseGallery] = shortcuts::kCtrl | shortcuts::kShift | 0x1B;
  result[shortcuts::PrivacyUnlock] = shortcuts::kCtrl | shortcuts::kAlt | shortcuts::kShift | 0x7B;
  return result;
}();
const ShortcutRelay::Session session{"A", 1, "C", 0};

struct Bridge {
  ShortcutRelay relay;
  ShortcutRelay::Holds routed;
  PressedKeys pressed;

  bool Input(int vk, bool down) {
    const KeyboardKey key{vk, vk == ctrl ? 29u : 0u, vk == ctrl};
    const bool result = relay.Route("A", {vk, down, key.scan_code, key.extended}, pressed, routed);
    UpdatePressedKey(pressed, key, down);
    return result;
  }

  bool HeldLocally(int vk) const {
    return ShortcutRelay::HeldLocally(pressed, routed, KeyboardKey{vk}.Id());
  }

  void Expect(std::initializer_list<int> expected) {
    const auto events = relay.Drain(session);
    Check(events && events->size() == expected.size(), "unexpected number of events");
    size_t i = 0;
    for (const int edge : expected) {
      const auto& key = events->at(i++);
      Check(edge == (key.is_down ? key.key_code : -key.key_code), "wrong order/direction");
      if (key.key_code == ctrl)
        Check(key.scan_code == 29 && key.extended, "lost right Ctrl metadata");
    }
  }
};

void TestChords() {
  Bridge b;
  Check(!b.Input(ctrl, true), "new session must default to off");
  b.relay.Start(session, bindings);
  Check(!b.Input('C', true) && !b.Input('C', false) && !b.Input(ctrl, false),
        "must not split an existing local chord");
  for (auto [modifier, key] : {std::pair{ctrl, int('C')}, {alt, 9}, {win, int('E')}}) {
    Check(b.Input(modifier, true) && b.Input(modifier, true) &&
          b.Input(key, true) && b.Input(key, false) && b.Input(modifier, false),
          "shortcut leaked to the bridge");
    b.Expect({modifier, key, -key, -modifier});
  }
  for (int key : {int('X'), kVkPacket, kVkCapsLock, kVkNumLock})
    Check(!b.Input(key, true) && !b.Input(key, false), "ordinary input must stay unchanged");
  Check(!b.Input(shift, true) && !b.Input('A', true) && !b.Input('A', false) &&
        !b.Input('1', true) && !b.Input('1', false), "shifted typing must stay unchanged");
  b.Expect({});
  b.Input(ctrl, true);
  b.Input('Z', true);
  b.Input('Z', false);
  b.Input(ctrl, false);
  b.Input(shift, false);
  b.Expect({shift, ctrl, 'Z', -'Z', -ctrl, -shift});
  b.Input(ctrl, true);
  b.Input(shift, true);
  b.Input(0x1B, true);  // ReleaseGallery
  b.Input(0x1B, false);
  b.Input(shift, false);
  b.Input(alt, true);
  b.Input(0x0D, true);  // ExitGame
  b.Input(0x0D, false);
  b.Input(shift, true);
  b.Input(0x7B, true);  // Windows privacy unlock
  b.Input(0x7B, false);
  b.Input(shift, false);
  b.Input(alt, false);
  b.Input(ctrl, false);
  b.Expect({ctrl, shift, -shift, alt, shift, -shift, -alt, -ctrl});
}

void TestCancellation() {
  for (const auto& peer : {"", "A", "C"}) {
    Bridge b;
    b.relay.Start(session, bindings);
    b.Input(ctrl, true);
    b.Expect({ctrl});
    b.Input('C', true);
    b.relay.Stop(peer);  // focus loss, upstream or downstream disconnect
    Check(!b.relay.Drain(session), "retired route retained queued events");
    Check(b.Input('C', true) && b.Input('C', false) && b.Input('W', true) && b.Input('W', false),
          "cancelled chord leaked a repeat, release or bare letter to the bridge");
    b.relay.Start(session, bindings);
    Check(b.Input(ctrl, true) && b.Input(ctrl, false), "old modifier escaped after re-enable");
    b.Expect({});
    Check(b.routed.empty(), "cancelled keys were not retired");
    b.Input(ctrl, true);
    b.Input(ctrl, false);
    b.Expect({ctrl, -ctrl});
  }
  for (const auto& other : {ShortcutRelay::Session{"A", 2, "C", 0},
                            {"A", 1, "C", 1}, {"A", 1, "D", 0}, {"D", 1, "C", 0}}) {
    Bridge b;
    b.relay.Start(session, bindings);
    b.Input(alt, true);
    Check(!b.relay.Drain(other) && !b.relay.Drain(session), "binding survived a session change");
  }
}

void TestLocalHoldsDuringDragAndText() {
  constexpr int escape = 0x1B;
  for (int modifier : {ctrl, alt, win}) {
    Bridge b;
    b.relay.Start(session, bindings);
    Check(b.Input(modifier, true) && b.Input(escape, true), "expected a relayed chord");
    Check(!b.HeldLocally(modifier), "text or drag cleanup must not toggle a routed modifier");
    Check(!b.HeldLocally(escape), "routed Escape cannot cancel a drag on the bridge");
    b.relay.Stop();
    Check(!b.HeldLocally(modifier) && !b.HeldLocally(escape),
          "focus loss must not turn a routed press into a local press");
    b.Input(escape, false);
    b.Input(modifier, false);
    Check(b.pressed.empty() && b.routed.empty(), "stale holds must retire on release");
    b.Input(modifier, true);
    b.Input(escape, true);
    Check(b.HeldLocally(modifier) && b.HeldLocally(escape), "lost a new local chord");
  }

  Bridge b;
  b.relay.Start(session, bindings);
  b.Input(shift, true);
  b.Input(ctrl, true);
  b.Input(escape, true);  // Reserved ReleaseGallery chord, suppressed on both desktops.
  Check(b.HeldLocally(shift) && !b.HeldLocally(ctrl) && !b.HeldLocally(escape),
        "only the mirrored Shift was pressed on the bridge");
  b.Expect({shift, ctrl});
}

void TestProtection() {
  Bridge b;
  b.relay.Start({"A", 1, "A", 0}, bindings);
  Check(!b.Input(win, true) && !b.Input(win, false), "reflected input to its origin");
  b.relay.Start(session, bindings);
  Check(!b.relay.Route("other", {ctrl, true}, {}, b.routed), "accepted a different controller");
  b.relay.Stop("other");
  b.Expect({});
  Check(!b.relay.Route("A", {ctrl, true}, {}, b.routed, true) && !b.relay.Drain(session),
        "a terminal edge must never start another hop");
  b.relay.Start(session, bindings);
  b.Input(ctrl, true);
  b.Input('V', true);
  // The physical release did not arrive. Repair in the same order as the receiver.
  for (auto release : ReconcileKeyboardState(b.pressed, {}))
    Check(b.Input(release.key_code, release.is_down), "heartbeat repair leaked locally");
  b.Expect({ctrl, 'V', -'V', -ctrl});
  b.Input(alt, true);
  for (int i = 0; i < 600; ++i) b.Input(9, true);
  Check(!b.relay.Drain(session), "overflow must close the route without replaying keys");
}

}  // namespace

int main() {
  TestChords();
  TestCancellation();
  TestLocalHoldsDuringDragAndText();
  TestProtection();
}
