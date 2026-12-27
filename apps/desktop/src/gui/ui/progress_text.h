/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-27
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PROGRESS_TEXT_H_
#define _PROGRESS_TEXT_H_

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>

#include "localization.h"

namespace crossdesk {

inline std::string FormatCountdown(long long seconds) {
  char time[32];
  if (seconds >= 3600)
    std::snprintf(time, sizeof(time), "%lld:%02lld:%02lld", seconds / 3600, seconds / 60 % 60,
                  seconds % 60);
  else
    std::snprintf(time, sizeof(time), "%02lld:%02lld", seconds / 60, seconds % 60);
  return time;
}

inline std::string FormatFileSize(double bytes, int precision = 2) {
  constexpr const char* units[] = {"B", "KB", "MB", "GB", "TB"};
  int unit = 0;
  while (bytes >= 1024 && unit < 4) {
    bytes /= 1024;
    ++unit;
  }
  char text[64];
  std::snprintf(text, sizeof(text), "%.*f %s", unit ? precision : 0, bytes, units[unit]);
  return text;
}

inline std::string FormatTransferRate(double rate_bps) {
  return FormatFileSize(rate_bps / 8.0, 1) + "/s";
}

inline std::string FormatQueuedFiles(size_t waiting, int language) {
  auto label = localization::Literal("{0} 个待传", language);
  if (const auto pos = label.find("{0}"); pos != std::string::npos)
    label.replace(pos, 3, std::to_string(waiting));
  return label;
}

inline std::string FormatTransferRemaining(double seconds, int language) {
  auto label = localization::Literal("预计剩余 {0}", language);
  std::string time = "--:--";
  if (seconds > 0 && seconds < static_cast<double>((std::numeric_limits<long long>::max)()))
    time = FormatCountdown(static_cast<long long>(std::ceil(seconds)));
  if (const auto pos = label.find("{0}"); pos != std::string::npos) label.replace(pos, 3, time);
  return label;
}

}  // namespace crossdesk

#endif
