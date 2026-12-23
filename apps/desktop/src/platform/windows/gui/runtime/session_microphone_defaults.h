/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SESSION_MICROPHONE_DEFAULTS_H_
#define _SESSION_MICROPHONE_DEFAULTS_H_

#include <array>
#include <chrono>
#include <string>

#include "features/devices/virtual_microphone.h"

namespace crossdesk {

// Used only by the interactive frontend, on its UI thread.
class SessionMicrophoneDefaults {
 public:
  void Recover();
  MicrophoneInputStatus SetSharing(std::uint64_t generation);
  void Refresh();

 private:
  std::uint64_t generation_ = 0;
  std::chrono::steady_clock::time_point next_check_{};
  MicrophoneInputStatus status_ = MicrophoneInputStatus::ready;
  std::array<bool, 3> selected_roles_{};
  // Cable endpoint ID followed by the original console, multimedia and
  // communications IDs.
  std::array<std::wstring, 4> snapshot_{};
};

}  // namespace crossdesk

#endif
