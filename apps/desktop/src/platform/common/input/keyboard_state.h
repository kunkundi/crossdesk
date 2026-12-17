/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _KEYBOARD_STATE_H_
#define _KEYBOARD_STATE_H_

#include <algorithm>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace crossdesk {

#ifdef __APPLE__
enum class MacSystemKey { None, MissionControl, Launchpad };
#endif

using KeyboardKeyId = std::pair<int, bool>;

inline constexpr int kVkCapsLock = 0x14;
inline constexpr int kVkNumLock = 0x90;
inline constexpr int kVkScrollLock = 0x91;

inline bool IsKeyboardLock(int key_code) {
  return key_code == kVkCapsLock || key_code == kVkNumLock || key_code == kVkScrollLock;
}

struct KeyboardKey {
  int key_code = 0;
  uint32_t scan_code = 0;
  bool extended = false;
  bool preserve_metadata = false;

  // Main Return and keypad Enter share VK_RETURN but can be held independently.
  KeyboardKeyId Id() const { return {key_code, key_code == 0x0D && extended}; }
};

using PressedKeys = std::map<KeyboardKeyId, KeyboardKey>;

inline void UpdatePressedKey(PressedKeys& pressed, const KeyboardKey& key,
                             bool down) {
  if (down)
    pressed[key.Id()] = key;
  else
    pressed.erase(key.Id());
}

struct KeyboardInput {
  int key_code = 0;
  bool is_down = false;
  uint32_t scan_code = 0;
  bool extended = false;
  bool preserve_metadata = false;
};

inline bool IsKeyboardModifier(int key_code) {
  return (key_code >= 0x10 && key_code <= 0x12) ||
         (key_code >= 0xA0 && key_code <= 0xA5) ||
         key_code == 0x5B || key_code == 0x5C;
}

// Reconcile state after capture overflow without replaying discarded shortcuts.
// Keep keys that are still held, release stale keys, then restore modifiers
// before ordinary keys. Metadata matters for Enter/numpad Enter, etc.
inline std::vector<KeyboardInput> ReconcileKeyboardState(
    const PressedKeys& current, const PressedKeys& desired) {
  const auto same_key = [](const KeyboardKey& a, const KeyboardKey& b) {
    return a.scan_code == b.scan_code && a.extended == b.extended &&
           a.preserve_metadata == b.preserve_metadata;
  };
  std::vector<KeyboardInput> result;
  for (const auto& [id, key] : current) {
    const auto it = desired.find(id);
    if (it == desired.end() || !same_key(key, it->second))
      result.push_back({key.key_code, false, key.scan_code, key.extended,
                        key.preserve_metadata});
  }
  // Release ordinary keys before modifiers as well.
  std::stable_partition(result.begin(), result.end(), [](const auto& key) {
    return !IsKeyboardModifier(key.key_code);
  });
  const auto releases = result.size();
  for (const auto& [id, key] : desired) {
    const auto it = current.find(id);
    if (it == current.end() || !same_key(key, it->second))
      result.push_back({key.key_code, true, key.scan_code, key.extended,
                        key.preserve_metadata});
  }
  std::stable_partition(result.begin() + releases, result.end(),
                        [](const auto& key) {
                          return IsKeyboardModifier(key.key_code);
                        });
  return result;
}

}  // namespace crossdesk

#endif
