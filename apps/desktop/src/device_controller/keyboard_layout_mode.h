/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _KEYBOARD_LAYOUT_MODE_H_
#define _KEYBOARD_LAYOUT_MODE_H_

#include <cstdint>

namespace crossdesk {

// Group control uses the lowest mode requested by any peer. Keep physical
// keys first, then let a host that needs punctuation keys take precedence
// over an older Mac that cannot report its input method.
enum class KeyboardLayoutMode {
  Physical,
  PhysicalWithText,  // Only committed text from typing tools uses the text channel.
  Ime,
  ImeFallback,
  Text
};

inline bool TranslatesLayoutKeys(KeyboardLayoutMode mode) {
  return mode >= KeyboardLayoutMode::Ime;
}

struct TypingKey {
  int vk;
  bool shift;
};

// Map both levels of the US keyboard used by the remote VK conversion.
// Native capture and window fallback must agree on the key behind a symbol.
inline TypingKey UsTypingKey(uint32_t character) {
  if (character < '!' || character > '~') return {};
  if (character >= 'a' && character <= 'z')
    return {static_cast<int>(character - 'a' + 'A'), false};
  if (character >= 'A' && character <= 'Z')
    return {static_cast<int>(character), true};

  static constexpr struct {
    uint32_t plain, shifted;
    int vk;
  } keys[] = {
      {'1', '!', '1'},  {'2', '@', '2'},  {'3', '#', '3'},  {'4', '$', '4'},
      {'5', '%', '5'},  {'6', '^', '6'},  {'7', '&', '7'},  {'8', '*', '8'},
      {'9', '(', '9'},  {'0', ')', '0'},  {'-', '_', 0xBD}, {'=', '+', 0xBB},
      {'`', '~', 0xC0}, {'[', '{', 0xDB}, {']', '}', 0xDD}, {'\\', '|', 0xDC},
      {';', ':', 0xBA}, {'\'', '"', 0xDE}, {',', '<', 0xBC}, {'.', '>', 0xBE},
      {'/', '?', 0xBF},
  };
  for (const auto& key : keys) {
    if (character == key.plain) return {key.vk, false};
    if (character == key.shifted) return {key.vk, true};
  }
  return {};
}

// Caps Lock changes the case reported by the controller, but the host
// already received the lock key. Keep matching letters on the IME key path.
inline int ImeTypingKey(uint32_t character, bool shift,
                        KeyboardLayoutMode mode = KeyboardLayoutMode::Ime,
                        bool caps_lock = false) {
  if (mode != KeyboardLayoutMode::Ime && mode != KeyboardLayoutMode::ImeFallback)
    return 0;
  const auto key = UsTypingKey(character);
  const bool letter = key.vk >= 'A' && key.vk <= 'Z';
  if (letter && caps_lock) shift = !shift;
  if (key.shift != shift) return 0;
  if (letter || mode == KeyboardLayoutMode::Ime) return key.vk;

  // Without a confirmed IME, preserve layout text except for letters,
  // candidate digits, syllable separators and paging keys.
  if (shift || character == '/' || character == '\\' || character == '`') return 0;
  return key.vk;
}

}  // namespace crossdesk

#endif
