/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _KEYBOARD_LAYOUT_MODE_H_
#define _KEYBOARD_LAYOUT_MODE_H_

#include <cstdint>

namespace crossdesk {

enum class KeyboardLayoutMode { Physical, Text, WindowsIme };

// Windows IMEs compose from key edges and use the number row to select
// candidates. Layout-specific and composed characters still travel as text.
inline int WindowsImeTypingKey(uint32_t character, bool shift) {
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
    case '\'': return 0xDE;
    default: return 0;
  }
}

}  // namespace crossdesk

#endif
