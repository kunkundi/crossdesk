/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-24
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PRIVACY_DISPLAY_OFF_H_
#define _PRIVACY_DISPLAY_OFF_H_

#include <atomic>
#include <cstdint>

namespace crossdesk {

// The privacy worker owns the input guard. Only the device thread may
// acquire, resize or release the EVDI output shared with window matching.
struct LinuxPrivacyDisplay {
  enum class State { idle, requested, releasing };
  std::atomic<State> state{State::idle};
  // Published by the device thread after a verified X11 capture. The
  // independent privacy guard must observe this same output in isolation.
  std::atomic<uint32_t> captured_output{0};
};

}  // namespace crossdesk

#endif
