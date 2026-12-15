/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-01
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MACOS_MODIFIER_SWAP_H_
#define _MACOS_MODIFIER_SWAP_H_

#include <remote_action.h>

#include <algorithm>
#include <cstddef>
#include <optional>

#include "../../../config_center/modifier_mapping.h"

namespace crossdesk {

class MacosModifierSwap {
 public:
#if defined(_WIN32) || defined(__APPLE__) || \
    (defined(__linux__) && !defined(__OHOS__))
  static constexpr bool kSupported = true;
#else
  static constexpr bool kSupported = false;
#endif

  // Windows and Linux controllers remap for macOS hosts. A macOS controller
  // remaps for Windows and Linux hosts.
  static constexpr bool AppliesTo(HostPlatform remote) {
#if defined(__APPLE__)
    return kSupported && (remote == HostPlatform::Windows ||
                          remote == HostPlatform::Linux);
#else
    return kSupported && remote == HostPlatform::MacOS;
#endif
  }

  // The mapping locked in by the modifiers now held, if any.
  std::optional<ModifierMapping> ChordMapping() const {
    return held_ ? std::optional(mapping_) : std::nullopt;
  }

  // A chord keeps the same mapping until all modifier keys handled here are
  // up. This also prevents two physical keys mapping to the same remote key
  // when the preference or the reported host platform changes mid-chord.
  bool Apply(RemoteAction& action, const ModifierMapping& requested) {
    if (held_ == 0) mapping_ = requested;
    if (action.type == ControlType::keyboard) {
      auto& key = action.k;
      const auto* physical = Lookup(key.key_value);
      if (!physical) return false;
      if (key.flag == KeyFlag::key_down)
        held_ |= physical->mask;
      else
        held_ &= ~physical->mask;
      const auto target = mapping_.Target(physical->group);
      if (target == physical->group) return false;
      const auto& remote = RemoteKey(target, physical->right);
      key.key_value = remote.key_value;
      key.scan_code = remote.scan_code;
      key.extended = remote.extended;
      return true;
    }
    if (action.type != ControlType::keyboard_state) return false;

    held_ = 0;
    bool changed = false;
    auto& state = action.ks;
    const auto count = (std::min)(state.pressed_count, kMaxKeyboardStateKeys);
    std::size_t written = 0;
    for (std::size_t i = 0; i < count; ++i) {
      auto key = state.pressed_keys[i];
      if (const auto* physical = Lookup(key.key_value)) {
        held_ |= physical->mask;
        const auto target = mapping_.Target(physical->group);
        if (target != physical->group) {
          key = RemoteKey(target, physical->right);
          changed = true;
          // Generic and left keys, or two local groups, can map to the same
          // remote key.
          const auto* begin = state.pressed_keys;
          if (std::any_of(begin, begin + written, [&](const auto& previous) {
                return previous.key_value == key.key_value;
              })) continue;
        }
      }
      state.pressed_keys[written++] = key;
    }
    state.pressed_count = written;
    return changed;
  }

 private:
  struct PhysicalKey {
    std::size_t key_value;
    unsigned mask;
    ModifierKey group;
    bool right;
  };

  static const PhysicalKey* Lookup(std::size_t key) {
    static constexpr PhysicalKey keys[] = {
        {0x11, 1, ModifierKey::Control, false},  // Generic Control
        {0xA2, 2, ModifierKey::Control, false},  // Left Control
        {0xA3, 4, ModifierKey::Control, true},   // Right Control
        {0x12, 8, ModifierKey::Alt, false},      // Generic Alt / Option
        {0xA4, 16, ModifierKey::Alt, false},     // Left Alt / Option
        {0xA5, 32, ModifierKey::Alt, true},      // Right Alt / Option
        {0x5B, 64, ModifierKey::Meta, false},    // Left Win / Command
        {0x5C, 128, ModifierKey::Meta, true},    // Right Win / Command
    };
    for (const auto& physical : keys)
      if (physical.key_value == key) return &physical;
    return nullptr;
  }

  static const KeyboardStateKey& RemoteKey(ModifierKey group, bool right) {
    static constexpr KeyboardStateKey keys[][2] = {
        {{0xA2, 0x1D, false}, {0xA3, 0x1D, true}},  // Left / right Control
        {{0xA4, 0x38, false}, {0xA5, 0x38, true}},  // Left / right Alt
        {{0x5B, 0x5B, true}, {0x5C, 0x5C, true}},   // Left / right Win
    };
    return keys[ModifierMapping::KeyIndex(group)][right ? 1 : 0];
  }

  unsigned held_ = 0;
  ModifierMapping mapping_;
};

}  // namespace crossdesk

#endif
