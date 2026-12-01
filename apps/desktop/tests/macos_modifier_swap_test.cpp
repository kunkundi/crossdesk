#include <cassert>
#include <iostream>

#include "features/input/macos_modifier_swap.h"
#include "keyboard_state.h"
#include "macos_keyboard_modifier_state.h"

using crossdesk::ControlType;
using crossdesk::HostPlatform;
using crossdesk::KeyboardKey;
using crossdesk::KeyFlag;
using crossdesk::MacKeyboardModifierState;
using crossdesk::PressedKeys;
using crossdesk::ReconcileKeyboardState;
using crossdesk::RemapMacosControlAndCommand;
using crossdesk::RemoteAction;
using crossdesk::kMacInjectedModifierCommand;
using crossdesk::kMacInjectedModifierControl;

namespace {

RemoteAction MakeKeyAction(std::size_t vk, uint32_t scan_code, bool extended,
                           KeyFlag flag) {
  RemoteAction action{};
  action.type = ControlType::keyboard;
  action.k.key_value = vk;
  action.k.scan_code = scan_code;
  action.k.extended = extended;
  action.k.flag = flag;
  return action;
}

void TestDisabledAndNonMacTargetsUntouched() {
  for (HostPlatform platform :
       {HostPlatform::Unknown, HostPlatform::Windows, HostPlatform::MacOS,
        HostPlatform::Linux, HostPlatform::IOS, HostPlatform::Android,
        HostPlatform::HarmonyOS}) {
    RemoteAction disabled = MakeKeyAction(0xA2, 0x1D, false, KeyFlag::key_down);
    assert(!RemapMacosControlAndCommand(disabled, platform, false));
    assert(disabled.k.key_value == 0xA2);
    assert(disabled.k.scan_code == 0x1D);
    assert(!disabled.k.extended);

    if (platform != HostPlatform::MacOS) {
      RemoteAction non_mac = MakeKeyAction(0xA2, 0x1D, false, KeyFlag::key_down);
      assert(!RemapMacosControlAndCommand(non_mac, platform, true));
      assert(non_mac.k.key_value == 0xA2);
      assert(non_mac.k.scan_code == 0x1D);
      assert(!non_mac.k.extended);
    }
  }

  RemoteAction mouse{};
  mouse.type = ControlType::mouse;
  assert(!RemapMacosControlAndCommand(mouse, HostPlatform::MacOS, true));
}

void TestSingleKeySwapMapping() {
  for (KeyFlag flag : {KeyFlag::key_down, KeyFlag::key_up}) {
    RemoteAction lctrl = MakeKeyAction(0xA2, 0x1D, false, flag);
    assert(RemapMacosControlAndCommand(lctrl, HostPlatform::MacOS, true));
    assert(lctrl.k.key_value == 0x5B);
    assert(lctrl.k.scan_code == 0x5B);
    assert(lctrl.k.extended);
    assert(lctrl.k.flag == flag);

    // Swapping a second time restores the original side-specific key.
    assert(RemapMacosControlAndCommand(lctrl, HostPlatform::MacOS, true));
    assert(lctrl.k.key_value == 0xA2);
    assert(lctrl.k.scan_code == 0x1D);
    assert(!lctrl.k.extended);

    RemoteAction rctrl = MakeKeyAction(0xA3, 0x1D, true, flag);
    assert(RemapMacosControlAndCommand(rctrl, HostPlatform::MacOS, true));
    assert(rctrl.k.key_value == 0x5C);
    assert(rctrl.k.scan_code == 0x5C);
    assert(rctrl.k.extended);
    assert(rctrl.k.flag == flag);

    assert(RemapMacosControlAndCommand(rctrl, HostPlatform::MacOS, true));
    assert(rctrl.k.key_value == 0xA3);
    assert(rctrl.k.scan_code == 0x1D);
    assert(rctrl.k.extended);

    RemoteAction generic_ctrl = MakeKeyAction(0x11, 0, false, flag);
    assert(RemapMacosControlAndCommand(generic_ctrl, HostPlatform::MacOS, true));
    assert(generic_ctrl.k.key_value == 0x5B);
    assert(generic_ctrl.k.scan_code == 0x5B);
    assert(generic_ctrl.k.extended);

    // Ordinary keys and other modifiers stay untouched.
    for (std::size_t untouched :
         {std::size_t{0x43}, std::size_t{0xA0}, std::size_t{0xA1},
          std::size_t{0xA4}, std::size_t{0xA5}, std::size_t{0x25}}) {
      RemoteAction key = MakeKeyAction(untouched, 0x2E, false, flag);
      assert(!RemapMacosControlAndCommand(key, HostPlatform::MacOS, true));
      assert(key.k.key_value == untouched);
      assert(key.k.scan_code == 0x2E);
      assert(!key.k.extended);
    }
  }
}

void TestKeyboardStateHeartbeatAndMacosConsistency() {
  // Ctrl+C pressed on Windows -> Command+C on macOS, both in key events and
  // keyboard_state heartbeats, so reconciliation produces zero drift.
  RemoteAction key_down = MakeKeyAction(0xA2, 0x1D, false, KeyFlag::key_down);
  assert(RemapMacosControlAndCommand(key_down, HostPlatform::MacOS, true));

  RemoteAction c_down = MakeKeyAction(0x43, 0x2E, false, KeyFlag::key_down);
  assert(!RemapMacosControlAndCommand(c_down, HostPlatform::MacOS, true));

  MacKeyboardModifierState mac_modifiers;
  assert(mac_modifiers.Update(static_cast<int>(key_down.k.key_value), true) ==
         kMacInjectedModifierCommand);

  PressedKeys host_pressed;
  host_pressed[static_cast<int>(key_down.k.key_value)] = KeyboardKey{
      static_cast<int>(key_down.k.key_value), key_down.k.scan_code,
      key_down.k.extended};
  host_pressed[static_cast<int>(c_down.k.key_value)] = KeyboardKey{
      static_cast<int>(c_down.k.key_value), c_down.k.scan_code,
      c_down.k.extended};

  RemoteAction heartbeat{};
  heartbeat.type = ControlType::keyboard_state;
  heartbeat.ks.seq = 1;
  heartbeat.ks.pressed_count = 2;
  heartbeat.ks.pressed_keys[0] = {0xA2, 0x1D, false};
  heartbeat.ks.pressed_keys[1] = {0x43, 0x2E, false};
  assert(RemapMacosControlAndCommand(heartbeat, HostPlatform::MacOS, true));
  assert(heartbeat.ks.pressed_count == 2);
  assert(heartbeat.ks.pressed_keys[0].key_value == 0x5B);
  assert(heartbeat.ks.pressed_keys[0].scan_code == 0x5B);
  assert(heartbeat.ks.pressed_keys[0].extended);
  assert(heartbeat.ks.pressed_keys[1].key_value == 0x43);

  PressedKeys desired_from_heartbeat;
  for (std::size_t i = 0; i < heartbeat.ks.pressed_count; ++i) {
    const auto& k = heartbeat.ks.pressed_keys[i];
    desired_from_heartbeat[static_cast<int>(k.key_value)] = {
        static_cast<int>(k.key_value), k.scan_code, k.extended};
  }
  assert(ReconcileKeyboardState(host_pressed, desired_from_heartbeat).empty());

  // Simultaneous Left Ctrl and Left Win swap cleanly without colliding.
  RemoteAction both{};
  both.type = ControlType::keyboard_state;
  both.ks.seq = 2;
  both.ks.pressed_count = 2;
  both.ks.pressed_keys[0] = {0xA2, 0x1D, false};
  both.ks.pressed_keys[1] = {0x5B, 0x5B, true};
  assert(RemapMacosControlAndCommand(both, HostPlatform::MacOS, true));
  assert(both.ks.pressed_count == 2);
  assert(both.ks.pressed_keys[0].key_value == 0x5B);
  assert(both.ks.pressed_keys[1].key_value == 0xA2);

  MacKeyboardModifierState win_as_ctrl;
  assert(win_as_ctrl.Update(static_cast<int>(both.ks.pressed_keys[1].key_value),
                            true) == kMacInjectedModifierControl);

  // Deduplicate generic VK_CONTROL + VK_LCONTROL if both appear in state.
  RemoteAction dup{};
  dup.type = ControlType::keyboard_state;
  dup.ks.seq = 3;
  dup.ks.pressed_count = 2;
  dup.ks.pressed_keys[0] = {0x11, 0, false};
  dup.ks.pressed_keys[1] = {0xA2, 0x1D, false};
  assert(RemapMacosControlAndCommand(dup, HostPlatform::MacOS, true));
  assert(dup.ks.pressed_count == 1);
  assert(dup.ks.pressed_keys[0].key_value == 0x5B);
}

}  // namespace

int main() {
  TestDisabledAndNonMacTargetsUntouched();
  TestSingleKeySwapMapping();
  TestKeyboardStateHeartbeatAndMacosConsistency();
  std::cout << "macOS Control/Command swap tests: PASS\n";
  return 0;
}
