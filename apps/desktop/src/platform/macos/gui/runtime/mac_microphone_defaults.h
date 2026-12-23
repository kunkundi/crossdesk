/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-23
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MAC_MICROPHONE_DEFAULTS_H_
#define _MAC_MICROPHONE_DEFAULTS_H_

#include <cstdint>
#include <memory>

#include "features/devices/virtual_microphone.h"

namespace crossdesk {

class MacMicrophoneDefaults {
 public:
  MacMicrophoneDefaults();
  ~MacMicrophoneDefaults();
  static bool HasCrossDeskMicrophone();
  MicrophoneInputStatus SetSharing(std::uint64_t generation);

 private:
  struct Change;
  std::unique_ptr<Change> change_;
  std::uint64_t generation_ = 0;
};

}  // namespace crossdesk

#endif
