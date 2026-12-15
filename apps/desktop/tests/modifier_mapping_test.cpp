#include "features/input/macos_modifier_swap.h"

#include <cstddef>
#include <iostream>

namespace {

using crossdesk::ControlType;
using crossdesk::KeyFlag;
using crossdesk::MacosModifierSwap;
using crossdesk::ModifierKey;
using crossdesk::ModifierMapping;
using crossdesk::RemoteAction;

int failures = 0;

void Expect(bool condition, const char* name) {
  if (condition) return;
  std::cerr << "FAILED: " << name << "\n";
  ++failures;
}

RemoteAction Key(std::size_t key_value, bool down) {
  RemoteAction action{};
  action.type = ControlType::keyboard;
  action.k.key_value = key_value;
  action.k.flag = down ? KeyFlag::key_down : KeyFlag::key_up;
  return action;
}

void TestPresetsAndStorage() {
  Expect(ModifierMapping{}.Preset() == ModifierMapping::kPresetByName,
         "identity is the by-name preset");
  for (int preset = 0; preset < ModifierMapping::kPresetCount; ++preset) {
    const auto mapping = ModifierMapping::FromPreset(preset);
    Expect(mapping.Preset() == preset, "preset round trip");
    Expect(ModifierMapping::Unpack(mapping.Pack()) == mapping, "pack round trip");
    const auto parsed = ModifierMapping::Parse(mapping.ToString());
    Expect(parsed && *parsed == mapping, "string round trip");
  }
  const ModifierMapping custom{ModifierKey::Meta, ModifierKey::Alt, ModifierKey::Meta};
  Expect(custom.Preset() == ModifierMapping::kPresetCustom, "custom preset");
  Expect(ModifierMapping::Unpack(custom.Pack()) == custom, "custom pack");
  const auto aliases = ModifierMapping::Parse("ctrl=ctrl, option=win ,cmd=alt");
  Expect(aliases && aliases->Preset() == ModifierMapping::kPresetSwapAltMeta,
         "parse aliases");
  Expect(!ModifierMapping::Parse(""), "reject empty");
  Expect(!ModifierMapping::Parse("shift=alt"), "reject unknown key");
  Expect(!ModifierMapping::Parse("alt=meta,alt=alt"), "reject duplicate key");
}

void TestCtrlCommandSwapMatchesOriginalTable() {
  MacosModifierSwap swap;
  const auto mapping =
      ModifierMapping::FromPreset(ModifierMapping::kPresetSwapControlMeta);
  auto action = Key(0x11, true);
  Expect(swap.Apply(action, mapping) && action.k.key_value == 0x5B &&
             action.k.scan_code == 0x5B && action.k.extended,
         "generic Ctrl -> left Win");
  action = Key(0xA3, true);
  Expect(swap.Apply(action, mapping) && action.k.key_value == 0x5C,
         "right Ctrl -> right Win");
  action = Key(0x5B, true);
  Expect(swap.Apply(action, mapping) && action.k.key_value == 0xA2 &&
             action.k.scan_code == 0x1D && !action.k.extended,
         "left Win -> left Ctrl");
  action = Key(0x5C, true);
  Expect(swap.Apply(action, mapping) && action.k.key_value == 0xA3 &&
             action.k.extended,
         "right Win -> right Ctrl");
  action = Key(0xA4, true);
  Expect(!swap.Apply(action, mapping) && action.k.key_value == 0xA4,
         "Alt unchanged by Ctrl/Command swap");
  action = Key(0x41, true);
  Expect(!swap.Apply(action, mapping), "letters unchanged");
}

void TestKeyPositionPreset() {
  MacosModifierSwap swap;
  const auto mapping = ModifierMapping::FromPreset(ModifierMapping::kPresetSwapAltMeta);
  auto action = Key(0xA2, true);
  Expect(!swap.Apply(action, mapping) && action.k.key_value == 0xA2,
         "Ctrl unchanged by key position");
  action = Key(0xA4, true);
  Expect(swap.Apply(action, mapping) && action.k.key_value == 0x5B,
         "left Option -> left Win");
  action = Key(0xA5, true);
  Expect(swap.Apply(action, mapping) && action.k.key_value == 0x5C,
         "right Option -> right Win");
  action = Key(0x5B, true);
  Expect(swap.Apply(action, mapping) && action.k.key_value == 0xA4 &&
             action.k.scan_code == 0x38 && !action.k.extended,
         "left Command -> left Alt");
  action = Key(0x5C, true);
  Expect(swap.Apply(action, mapping) && action.k.key_value == 0xA5 &&
             action.k.scan_code == 0x38 && action.k.extended,
         "right Command -> right Alt");
}

void TestMappingIsKeptUntilChordEnds() {
  MacosModifierSwap swap;
  const auto position = ModifierMapping::FromPreset(ModifierMapping::kPresetSwapAltMeta);
  auto action = Key(0x5B, true);
  swap.Apply(action, position);
  action = Key(0xA4, true);
  swap.Apply(action, ModifierMapping{});
  Expect(action.k.key_value == 0x5B, "mapping kept while modifiers are held");
  action = Key(0xA4, false);
  swap.Apply(action, ModifierMapping{});
  action = Key(0x5B, false);
  Expect(swap.Apply(action, ModifierMapping{}) && action.k.key_value == 0xA4,
         "release uses the chord's mapping");
  action = Key(0x5B, true);
  Expect(!swap.Apply(action, ModifierMapping{}), "new chord uses new mapping");
}

void TestRemoteModifierLookup() {
  // Paste and the Mission Control key ask which remote modifiers are held.
  const ModifierMapping by_name;
  const auto swap = ModifierMapping::FromPreset(ModifierMapping::kPresetSwapControlMeta);
  const auto position = ModifierMapping::FromPreset(ModifierMapping::kPresetSwapAltMeta);
  Expect(by_name.Sends(ModifierKey::Control, true, false, false) &&
             !by_name.Sends(ModifierKey::Control, false, true, true),
         "by name, only Ctrl sends Ctrl");
  Expect(swap.Sends(ModifierKey::Control, false, false, true) &&
             !swap.Sends(ModifierKey::Control, true, false, false),
         "swapped, Command sends Ctrl");
  Expect(position.Sends(ModifierKey::Meta, false, true, false) &&
             !position.Sends(ModifierKey::Meta, false, false, true),
         "by position, Option sends Win");
  Expect(by_name.LocalFor(ModifierKey::Meta) == ModifierKey::Meta &&
             swap.LocalFor(ModifierKey::Meta) == ModifierKey::Control &&
             position.LocalFor(ModifierKey::Meta) == ModifierKey::Alt,
         "local key that sends Win");
  const ModifierMapping no_win{ModifierKey::Control, ModifierKey::Alt, ModifierKey::Control};
  Expect(!no_win.LocalFor(ModifierKey::Meta), "no local key sends Win");

  MacosModifierSwap state;
  Expect(!state.ChordMapping(), "no chord");
  auto action = Key(0xA4, true);
  state.Apply(action, position);
  Expect(state.ChordMapping() == position, "a held chord exposes its mapping");
  action = Key(0xA4, false);
  state.Apply(action, by_name);
  Expect(!state.ChordMapping(), "the chord ends with its last key");
}

void TestKeyboardState() {
  MacosModifierSwap swap;
  RemoteAction action{};
  action.type = ControlType::keyboard_state;
  action.ks.pressed_count = 3;
  action.ks.pressed_keys[0] = {0x11, 0x1D, false};
  action.ks.pressed_keys[1] = {0xA2, 0x1D, false};
  action.ks.pressed_keys[2] = {0x43, 0x2E, false};
  Expect(swap.Apply(action,
                    ModifierMapping::FromPreset(ModifierMapping::kPresetSwapControlMeta)),
         "state changed");
  Expect(action.ks.pressed_count == 2 && action.ks.pressed_keys[0].key_value == 0x5B &&
             action.ks.pressed_keys[1].key_value == 0x43,
         "generic and left Ctrl collapse to one left Win");

  MacosModifierSwap other;
  RemoteAction unchanged{};
  unchanged.type = ControlType::keyboard_state;
  unchanged.ks.pressed_count = 1;
  unchanged.ks.pressed_keys[0] = {0xA2, 0x1D, false};
  Expect(!other.Apply(unchanged,
                      ModifierMapping::FromPreset(ModifierMapping::kPresetSwapAltMeta)) &&
             unchanged.ks.pressed_count == 1,
         "unmapped state left alone");
}

}  // namespace

int main() {
  TestPresetsAndStorage();
  TestCtrlCommandSwapMatchesOriginalTable();
  TestKeyPositionPreset();
  TestMappingIsKeptUntilChordEnds();
  TestRemoteModifierLookup();
  TestKeyboardState();
  if (failures != 0) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "modifier_mapping_test passed\n";
  return 0;
}
