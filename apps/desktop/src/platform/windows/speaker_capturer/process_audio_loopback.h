/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PROCESS_AUDIO_LOOPBACK_H_
#define _PROCESS_AUDIO_LOOPBACK_H_

#include <windows.h>
#include <wrl/wrappers/corewrappers.h>

#include <atomic>
#include <thread>

#include "speaker_capturer.h"

namespace crossdesk {

class ProcessAudioLoopback {
 public:
  ~ProcessAudioLoopback() { Stop(); }
  static bool IsSupported();
  bool Start(const SpeakerCapturer::speaker_data_cb& callback);
  void Stop();
  bool IsRunning() const { return running_.load(); }

 private:
  Microsoft::WRL::Wrappers::Event stop_;
  std::thread thread_;
  std::atomic<bool> running_{false};
};
}  // namespace crossdesk

#endif
