/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-23
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SYSTEM_AUDIO_FORMAT_H_
#define _SYSTEM_AUDIO_FORMAT_H_

#include <cstddef>
#include <cstdint>

namespace crossdesk::system_audio {

// Interleaved left/right signed PCM. Opus timestamps count samples per channel.
inline constexpr int kSampleRate = 48000;
inline constexpr int kChannels = 2;
inline constexpr int kSamplesPerPacket = kSampleRate / 100;  // 10 ms
inline constexpr int kBytesPerFrame = kChannels * sizeof(int16_t);
inline constexpr int kBytesPerMs = kSampleRate / 1000 * kBytesPerFrame;
inline constexpr int kMaxDecodedBytes = 120 * kBytesPerMs;

inline bool ValidPcmSize(size_t bytes) {
  return bytes && bytes <= kMaxDecodedBytes && bytes % kBytesPerFrame == 0;
}

}  // namespace crossdesk::system_audio

#endif
