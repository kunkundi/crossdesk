/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _KEYBOARD_LAYOUT_MODE_H_
#define _KEYBOARD_LAYOUT_MODE_H_

#include <cstdint>

namespace crossdesk {

// PhysicalWithText accepts committed Unicode from typing tools while leaving
// ordinary keys (including IME composition) on the physical path.
enum class KeyboardLayoutMode { Physical, PhysicalWithText, Text, Ime };

inline bool TranslatesLayoutKeys(KeyboardLayoutMode mode) {
  return mode == KeyboardLayoutMode::Text || mode == KeyboardLayoutMode::Ime;
}

// IMEs compose from key edges and use the number row to select candidates.
// Return the corresponding Windows VK, or 0 to keep the layout text.
inline int ImeTypingKey(uint32_t character, bool shift) {
  if (character >= 'a' && character <= 'z' && !shift) return character - 'a' + 'A';
  if (character >= 'A' && character <= 'Z' && shift) return character;
  if (shift) return 0;
  if (character >= '0' && character <= '9') return character;
  // Syllable separators, double-pinyin keys and common candidate paging keys.
  switch (character) {
    case ';': return 0xBA;
    case '=': return 0xBB;
    case ',': return 0xBC;
    case '-': return 0xBD;
    case '.': return 0xBE;
    case '[': return 0xDB;
    case ']': return 0xDD;
    case '\'': return 0xDE;
    default: return 0;
  }
}

}  // namespace crossdesk

#endif
