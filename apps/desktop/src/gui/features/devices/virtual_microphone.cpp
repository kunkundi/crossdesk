#include "virtual_microphone.h"

#ifndef __OHOS__
#include <SDL3/SDL_audio.h>

#include <string_view>

#include "rd_log.h"
#endif

namespace crossdesk {

#ifndef __OHOS__
namespace {

constexpr int kSampleRate = 48000;
constexpr int kMaxQueueBytes = kSampleRate * sizeof(std::int16_t) / 4;

bool IsVirtualCable(std::string_view name) {
#if defined(__APPLE__)
  return name == "CrossDesk Microphone";
#elif defined(_WIN32)
  // Windows can localize or rename the speaker pin (e.g. 扬声器). The
  // standard driver keeps its adapter name distinct from A+B, C+D and Hi-Fi.
  return name.ends_with(" (VB-Audio Virtual Cable)") || name == "CABLE Input";
#else
  return false;
#endif
}

// Look up a physical device explicitly. Opening the default playback device
// would route speech to the host's speakers and follow output-device changes.
SDL_AudioDeviceID FindVirtualCable() {
  int count = 0;
  auto* devices = SDL_GetAudioPlaybackDevices(&count);
  SDL_AudioDeviceID match = 0;
  for (int i = 0; i < count; ++i) {
    const char* name = SDL_GetAudioDeviceName(devices[i]);
    if (name && IsVirtualCable(name)) {
#ifdef _WIN32
      // Prefer the main playback pin; Pack46 also exposes a 16-channel line.
      if (std::string_view(name).starts_with("CABLE In 16")) {
        if (!match) match = devices[i];
        continue;
      }
#endif
      match = devices[i];
      break;
    }
  }
  SDL_free(devices);
  return match;
}

}  // namespace
#endif

#ifdef _WIN32
bool VirtualMicrophone::HasCableEndpoint() { return FindVirtualCable() != 0; }
#endif

VirtualMicrophone::VirtualMicrophone() = default;

VirtualMicrophone::~VirtualMicrophone() { Close(); }

bool VirtualMicrophone::Open() {
#ifdef __OHOS__
  return false;
#else
  std::lock_guard lock(mutex_);
  if (stream_) return true;
  const auto device = FindVirtualCable();
  if (!device) {
#ifdef __APPLE__
    LOG_WARN("Core Audio did not publish the bundled CrossDesk Microphone");
#else
    LOG_WARN("Microphone forwarding requires a virtual audio cable on the host");
#endif
    return false;
  }

  SDL_AudioSpec pcm{};
  pcm.format = SDL_AUDIO_S16;
  pcm.channels = 1;
  pcm.freq = kSampleRate;
  stream_ = SDL_OpenAudioDeviceStream(device, &pcm, nullptr, nullptr);
  if (!stream_ || !SDL_ResumeAudioStreamDevice(stream_)) {
    LOG_WARN("Cannot open the virtual microphone output: {}", SDL_GetError());
    CloseLocked();
    return false;
  }
  physical_device_ = device;
  logical_device_ = SDL_GetAudioStreamDevice(stream_);
  return true;
#endif
}

bool VirtualMicrophone::Push(const void* pcm, std::size_t bytes) {
#ifdef __OHOS__
  return false;
#else
  if (!pcm || !bytes || bytes % sizeof(std::int16_t) || bytes > kMaxQueueBytes)
    return false;
  std::lock_guard lock(mutex_);
  if (!stream_) return false;

  const int queued = SDL_GetAudioStreamQueued(stream_);
  const int length = static_cast<int>(bytes);
  // Drop stale speech if output has stalled.
  bool writable = queued >= 0;
  if (queued > kMaxQueueBytes - length) writable = SDL_ClearAudioStream(stream_);
  if (writable && SDL_PutAudioStreamData(stream_, pcm, length)) {
#ifdef _WIN32
    receiving_.store(true, std::memory_order_relaxed);
#endif
    return true;
  }
  LOG_WARN("Cannot feed the virtual microphone: {}", SDL_GetError());
  CloseLocked();
  return false;
#endif
}

bool VirtualMicrophone::DeviceRemoved(std::uint32_t device) {
  std::lock_guard lock(mutex_);
  if (!stream_ || (device != physical_device_ && device != logical_device_)) return false;
  CloseLocked();
  return true;
}

void VirtualMicrophone::CloseLocked() {
#ifdef _WIN32
  receiving_.store(false, std::memory_order_relaxed);
#endif
#ifndef __OHOS__
  if (stream_) SDL_DestroyAudioStream(stream_);
  stream_ = nullptr;
  physical_device_ = 0;
  logical_device_ = 0;
#endif
}

void VirtualMicrophone::Close() {
  std::lock_guard lock(mutex_);
  CloseLocked();
}

}  // namespace crossdesk
