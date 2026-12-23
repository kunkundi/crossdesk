/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-15
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _AUDIO_H_
#define _AUDIO_H_

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <ohaudio/native_audiorenderer.h>
#include <ohaudio/native_audiocapturer.h>
#include <mobile_microphone.h>
#include <system_audio_format.h>

namespace crossdesk::harmony {
class MicrophoneInput : public mobile_controller::MicrophoneSamples {
 public:
  bool Start();
  void Stop();
 private:
  OH_AudioCapturer* capturer_ = nullptr;
};

class AudioPlayer {
 public:
  ~AudioPlayer() { Stop(); }
  bool Start();
  void Stop();
  void Push(const char* data, size_t size);
 private:
  void Render(void* buffer, size_t size);
  static constexpr size_t kBytesPerMs = system_audio::kBytesPerMs;
  OH_AudioRenderer* renderer_ = nullptr;
  std::mutex mutex_;
  std::array<uint8_t, 200 * kBytesPerMs> pcm_;
  size_t head_ = 0;
  size_t queued_ = 0;
  bool accepting_ = false;
  bool priming_ = true;
  std::chrono::steady_clock::time_point first_input_;
  uint64_t rendered_bytes_ = 0;
};

}

#endif
