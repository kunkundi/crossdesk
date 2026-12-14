/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-15
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _UNICODE_KEY_PACKET_H_
#define _UNICODE_KEY_PACKET_H_

#include <cstddef>
#include <cstdint>
#include <utility>

namespace crossdesk {

inline constexpr int kVkPacket = 0xE7;

// One UTF-16 unit per VK_PACKET down. Keep the pending high surrogate local
// to the capture or sending peer. The Windows hook must not allocate.
class UnicodeKeyPacket {
 public:
  void Reset() { high_ = 0; }

  template <std::size_t N>
  int Decode(uint32_t unit, char (&utf8)[N]) {
    static_assert(N >= 4);
    const auto high = std::exchange(high_, 0);
    if (!unit || unit > 0xffff) return 0;
    if (unit >= 0xd800 && unit <= 0xdbff) {
      high_ = unit;
      return 0;
    }
    if (unit >= 0xdc00 && unit <= 0xdfff) {
      if (!high) return 0;
      unit = 0x10000 + ((high - 0xd800) << 10) + (unit - 0xdc00);
    }
    if (unit < 0x80) {
      utf8[0] = static_cast<char>(unit);
      return 1;
    }
    const int length = unit < 0x800 ? 2 : unit < 0x10000 ? 3 : 4;
    for (int i = length - 1; i > 0; --i) {
      utf8[i] = static_cast<char>(0x80 | (unit & 0x3f));
      unit >>= 6;
    }
    const int prefix = length == 2 ? 0xc0 : length == 3 ? 0xe0 : 0xf0;
    utf8[0] = static_cast<char>(prefix | unit);
    return length;
  }

 private:
  uint32_t high_ = 0;
};

}  // namespace crossdesk

#endif
