/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-10
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _TEMPORARY_PASSWORD_H_
#define _TEMPORARY_PASSWORD_H_

#include <algorithm>
#include <chrono>
#include <string>
#include <string_view>

namespace crossdesk {
struct TemporaryPassword {
  using Clock = std::chrono::steady_clock;
  using WallClock = std::chrono::system_clock;
  static constexpr std::string_view alphabet = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ";
  std::string id, code;
  Clock::time_point expires{};
  WallClock::time_point wall_expires{};
  static constexpr int unlimited = -1;
  static constexpr int max_uses = 9999;
  int remaining_uses = unlimited;

  static bool ValidUses(int uses) {
    return uses == unlimited || (uses > 0 && uses <= max_uses);
  }

  static constexpr int max_minutes = 7 * 24 * 60;
  static bool ValidDuration(int minutes) {
    return minutes == 5 || minutes == 10 || minutes == 30 || minutes == 60 ||
           minutes == 24 * 60 || minutes == max_minutes;
  }

  static std::string Normalize(std::string_view text) {
    if (text.size() != 8 && !(text.size() == 9 && text[4] == '-')) return {};
    std::string code;
    for (size_t i = 0; i < text.size(); ++i) {
      if (text.size() == 9 && i == 4) continue;
      char c = text[i];
      if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
      if (alphabet.find(c) == alphabet.npos) return {};
      code += c;
    }
    return code;
  }

  int Remaining() const {
    if (id.empty()) return 0;
    // Some monotonic clocks pause during suspend. A clock rollback must also
    // never extend the original lifetime.
    using Seconds = std::chrono::seconds;
    const auto remaining = std::min(std::chrono::ceil<Seconds>(expires - Clock::now()),
                                    std::chrono::ceil<Seconds>(wall_expires - WallClock::now()));
    return static_cast<int>(std::max(Seconds::zero(), remaining).count());
  }
};
}  // namespace crossdesk

#endif
