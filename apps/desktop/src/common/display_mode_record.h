/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-15
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_MODE_RECORD_H_
#define _DISPLAY_MODE_RECORD_H_

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

namespace crossdesk {

// Compare these signatures with freshly enumerated modes. Never deserialize
// a native handle, driver structure or server-local mode ID from disk.
struct DisplayModeRecord {
  using Mode = std::vector<uint64_t>;
  Mode original;
  Mode applied;
  std::array<int, 4> screen{};  // X11 root dimensions in pixels and millimeters.
  Mode previous{};  // Also valid if interrupted during a subsequent switch.

  bool Matches(const Mode& current) const {
    return current == applied || (!previous.empty() && current == previous);
  }
};

using BeforeDisplayModeChange = std::function<bool(const DisplayModeRecord&)>;

}  // namespace crossdesk

#endif
