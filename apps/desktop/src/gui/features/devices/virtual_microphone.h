/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-02
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _VIRTUAL_MICROPHONE_H_
#define _VIRTUAL_MICROPHONE_H_

#include <cstddef>
#include <cstdint>
#include <mutex>

struct SDL_AudioStream;

namespace crossdesk {

// Feeds decoded 48 kHz, mono, signed 16-bit PCM into the playback side
// of the host's virtual cable. Other applications record its capture side.
class VirtualMicrophone {
 public:
  ~VirtualMicrophone();

  bool Open();
  bool Push(const void* pcm, std::size_t bytes);
  bool DeviceRemoved(std::uint32_t device);
  void Close();

 private:
  void CloseLocked();

  std::mutex mutex_;
  SDL_AudioStream* stream_ = nullptr;
  std::uint32_t physical_device_ = 0;
  std::uint32_t logical_device_ = 0;
};

}  // namespace crossdesk

#endif
