/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-02
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _VIRTUAL_MICROPHONE_H_
#define _VIRTUAL_MICROPHONE_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>

struct SDL_AudioStream;

namespace crossdesk {

// Only a pending restore delays local capture or application shutdown.
enum class MicrophoneInputStatus { ready, pending, failed, disconnected };

// Feeds decoded 48 kHz, mono, signed 16-bit PCM into the playback side
// of the host's virtual cable. Other applications record its capture side.
class VirtualMicrophone {
 public:
  VirtualMicrophone();
  ~VirtualMicrophone();

#ifdef _WIN32
  static bool HasCableEndpoint();
#elif defined(__linux__) && !defined(__OHOS__)
  MicrophoneInputStatus UpdateDefaultInput(bool enabled);
#endif
  // Opening the endpoint can precede controller permission and the first PCM.
  std::uint64_t ReceivingGeneration() const { return receiving_.load(); }
  bool Open(std::uint32_t request);
  bool Push(const void* pcm, std::size_t bytes);
  bool DeviceRemoved(std::uint32_t device);
  void Close();

 private:
  void BeginRequestLocked(std::uint32_t request) {
    if (request_ == request) return;
    request_ = request;
    receiving_ = 0;
    if (++generation_ == 0) ++generation_;
  }
  std::uint32_t request_ = 0;
  std::uint64_t generation_ = 0;
  std::atomic<std::uint64_t> receiving_{0};
  std::mutex mutex_;
  void CloseLocked();
#if defined(__linux__) && !defined(__OHOS__)
  struct PulseCable;
  std::unique_ptr<PulseCable> cable_;
  std::future<void> cleanup_;
#else
  SDL_AudioStream* stream_ = nullptr;
  std::uint32_t physical_device_ = 0;
  std::uint32_t logical_device_ = 0;
#endif
};

}  // namespace crossdesk

#endif
