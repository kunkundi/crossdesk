/*
 * Copyright (c) 2026 CrossDesk contributors.
 */

#ifndef CROSSDESK_GUI_MACOS_MODIFIER_SWAP_H_
#define CROSSDESK_GUI_MACOS_MODIFIER_SWAP_H_

#include <remote_action.h>

#include <cstddef>
#include <cstdint>

namespace crossdesk {

// Swap Windows Control and Windows (Command) virtual-key codes and scan-code
// metadata so Windows controllers can map Ctrl <-> Command on macOS hosts.
inline bool SwapControlAndCommandKey(std::size_t& key_value,
                                     uint32_t& scan_code, bool& extended) {
  switch (key_value) {
    case 0x11:  // VK_CONTROL (generic) -> VK_LWIN (Left Command)
    case 0xA2:  // VK_LCONTROL -> VK_LWIN (Left Command)
      key_value = 0x5B;
      scan_code = 0x5B;
      extended = true;
      return true;
    case 0xA3:  // VK_RCONTROL -> VK_RWIN (Right Command)
      key_value = 0x5C;
      scan_code = 0x5C;
      extended = true;
      return true;
    case 0x5B:  // VK_LWIN (Left Command) -> VK_LCONTROL
      key_value = 0xA2;
      scan_code = 0x1D;
      extended = false;
      return true;
    case 0x5C:  // VK_RWIN (Right Command) -> VK_RCONTROL
      key_value = 0xA3;
      scan_code = 0x1D;
      extended = true;
      return true;
    default:
      return false;
  }
}

// Remap outgoing keyboard events and keyboard state heartbeats targeting macOS.
// Returns true when at least one key in |action| was modified.
inline bool RemapMacosControlAndCommand(RemoteAction& action,
                                        HostPlatform remote_platform,
                                        bool swap_enabled) {
  if (!swap_enabled || remote_platform != HostPlatform::MacOS) {
    return false;
  }

  if (action.type == ControlType::keyboard) {
    return SwapControlAndCommandKey(action.k.key_value, action.k.scan_code,
                                    action.k.extended);
  }

  if (action.type == ControlType::keyboard_state) {
    const std::size_t count = action.ks.pressed_count < kMaxKeyboardStateKeys
                                  ? action.ks.pressed_count
                                  : kMaxKeyboardStateKeys;
    bool changed = false;
    std::size_t out_count = 0;
    for (std::size_t i = 0; i < count; ++i) {
      KeyboardStateKey key = action.ks.pressed_keys[i];
      if (SwapControlAndCommandKey(key.key_value, key.scan_code,
                                   key.extended)) {
        changed = true;
      }
      bool duplicate = false;
      for (std::size_t j = 0; j < out_count; ++j) {
        if (action.ks.pressed_keys[j].key_value == key.key_value) {
          duplicate = true;
          break;
        }
      }
      if (!duplicate) {
        action.ks.pressed_keys[out_count++] = key;
      }
    }
    action.ks.pressed_count = out_count;
    return changed;
  }

  return false;
}

}  // namespace crossdesk

#endif  // CROSSDESK_GUI_MACOS_MODIFIER_SWAP_H_
