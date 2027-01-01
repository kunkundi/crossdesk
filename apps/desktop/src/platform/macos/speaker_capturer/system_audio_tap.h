/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-03
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SYSTEM_AUDIO_TAP_H_
#define _SYSTEM_AUDIO_TAP_H_

#include <atomic>
#include <thread>
#include <CoreAudio/CoreAudio.h>

#include "speaker_capturer.h"

struct SDL_AudioStream;

namespace crossdesk {

class SystemAudioTap {
 public:
  ~SystemAudioTap();
  bool Start(SpeakerCapturer::speaker_data_cb callback, bool mute_local_output);
  void Stop();
  bool IsRunning() const;

 private:
  void Deliver();
  AudioObjectID tap_ = kAudioObjectUnknown;
  AudioObjectID aggregate_ = kAudioObjectUnknown;
  AudioDeviceIOProcID io_ = nullptr;
  SDL_AudioStream* pcm_ = nullptr;
  std::atomic<bool> running_{false};
  std::thread delivery_;
  SpeakerCapturer::speaker_data_cb callback_;
};

}  // namespace crossdesk

#endif
