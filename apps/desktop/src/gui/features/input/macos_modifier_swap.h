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

namespace crossdesk {

class MacosModifierSwap {
 public:
#if defined(_WIN32) || defined(__APPLE__) || \
    (defined(__linux__) && !defined(__OHOS__))
  static constexpr bool kSupported = true;
#else
  static constexpr bool kSupported = false;
#endif

  // Windows and Linux controllers swap for macOS hosts. A macOS controller
  // swaps for Windows and Linux hosts.
  static constexpr bool AppliesTo(HostPlatform remote) {
#if defined(__APPLE__)
    return kSupported && (remote == HostPlatform::Windows ||
                          remote == HostPlatform::Linux);
#else
    return kSupported && remote == HostPlatform::MacOS;
#endif
  }

  bool SwapsCurrentChord() const { return swap_ && held_ != 0; }

  // A chord keeps the same mapping until all Ctrl and Win/Super keys are up.
  // This also prevents two physical keys mapping to the same remote key
  // when the preference or the reported host platform changes mid-chord.
  bool Apply(RemoteAction& action, bool requested) {
    if (held_ == 0) swap_ = requested;
    if (action.type == ControlType::keyboard) {
      auto& key = action.k;
      const auto* mapping = Lookup(key.key_value);
      if (!mapping) return false;
      if (key.flag == KeyFlag::key_down)
        held_ |= mapping->mask;
      else
        held_ &= ~mapping->mask;
      if (!swap_) return false;
      key.key_value = mapping->remote.key_value;
      key.scan_code = mapping->remote.scan_code;
      key.extended = mapping->remote.extended;
      return true;
    }
    if (action.type != ControlType::keyboard_state) return false;

    held_ = 0;
    auto& state = action.ks;
    const auto count = (std::min)(state.pressed_count, kMaxKeyboardStateKeys);
    std::size_t written = 0;
    for (std::size_t i = 0; i < count; ++i) {
      auto key = state.pressed_keys[i];
      if (const auto* mapping = Lookup(key.key_value)) {
        held_ |= mapping->mask;
        if (swap_) {
          key = mapping->remote;
          // Generic and left Ctrl both map to left Command.
          const auto* begin = state.pressed_keys;
          if (std::any_of(begin, begin + written, [&](const auto& previous) {
                return previous.key_value == key.key_value;
              })) continue;
        }
      }
      state.pressed_keys[written++] = key;
    }
    state.pressed_count = written;
    return swap_ && held_ != 0;
  }

 private:
  struct Mapping {
    std::size_t physical;
    unsigned mask;
    KeyboardStateKey remote;
  };

  static const Mapping* Lookup(std::size_t key) {
    static constexpr Mapping mappings[] = {
        {0x11, 1, {0x5B, 0x5B, true}},   // Generic Control -> left Command
        {0xA2, 2, {0x5B, 0x5B, true}},   // Left Control -> left Command
        {0xA3, 4, {0x5C, 0x5C, true}},   // Right Control -> right Command
        {0x5B, 8, {0xA2, 0x1D, false}},  // Left Win -> left Control
        {0x5C, 16, {0xA3, 0x1D, true}},  // Right Win -> right Control
    };
    for (const auto& mapping : mappings)
      if (mapping.physical == key) return &mapping;
    return nullptr;
  }

  unsigned held_ = 0;
  bool swap_ = false;
};

}  // namespace crossdesk

#endif
