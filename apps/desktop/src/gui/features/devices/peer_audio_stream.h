/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-07
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PEER_AUDIO_STREAM_H_
#define _PEER_AUDIO_STREAM_H_

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <system_audio_format.h>

struct SDL_AudioStream;

namespace crossdesk {

// One bound stream per remote. Its address stays fixed for the SDL callback.
class PeerAudioStream {
 public:
  PeerAudioStream() = default;
  ~PeerAudioStream();
  PeerAudioStream(const PeerAudioStream&) = delete;
  PeerAudioStream& operator=(const PeerAudioStream&) = delete;

  bool Open(uint32_t device);
  bool Push(const char* data, size_t size);

 private:
  SDL_AudioStream* stream_ = nullptr;
#ifndef __OHOS__
  // Both the producer and the device callback access these under SDL's stream lock.
  static constexpr int kBytesPerMs = system_audio::kBytesPerMs;
  static constexpr auto kPrebuffer = std::chrono::milliseconds(40);
  std::array<char, kPrebuffer.count() * kBytesPerMs> pending_;
  size_t pending_bytes_ = 0;
  std::chrono::steady_clock::time_point first_input_;
  bool priming_ = true;
  bool SubmitPending();
  void OnGet(int missing_bytes);
#endif
};

}  // namespace crossdesk

#endif
