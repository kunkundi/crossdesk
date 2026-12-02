#include "features/devices/microphone_capture.h"

#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_error.h>

#include <string_view>

namespace crossdesk {

MicrophoneCapture::~MicrophoneCapture() { Stop(); }

bool MicrophoneCapture::Start() {
  if (stream_) return true;
  error_.clear();
#ifdef __APPLE__
  if (waiting_for_permission_) return true;
  const auto permission = CheckPermission(true);
  waiting_for_permission_ = permission == Permission::pending;
  if (waiting_for_permission_) return true;
  if (permission == Permission::denied) return false;
#endif
  return Open();
}

bool MicrophoneCapture::Open() {
#ifdef __OHOS__
  error_ = "Microphone recording is unavailable on this controller.";
  return false;
#else
  const char* driver = SDL_GetCurrentAudioDriver();
  if (driver && std::string_view(driver) == "dummy") {
    error_ = "No audio recording device is available.";
    return false;
  }
  SDL_AudioSpec spec{};
  spec.freq = 48000;
  spec.channels = 1;
  spec.format = SDL_AUDIO_S16;
  stream_ = SDL_OpenAudioDeviceStream(
      SDL_AUDIO_DEVICE_DEFAULT_RECORDING, &spec,
      [](void*, SDL_AudioStream* stream, int, int available) {
        // The GUI can stall or sleep. Bound the live backlog on the capture
        // thread so resuming never transmits a long burst of stale speech.
        constexpr int max_bytes = 48000 * sizeof(int16_t) / 4;
        if (available > max_bytes) SDL_ClearAudioStream(stream);
      },
      nullptr);
  if (stream_ && SDL_ResumeAudioStreamDevice(stream_)) return true;
  error_ = SDL_GetError();
  Stop();
  return false;
#endif
}

bool MicrophoneCapture::Drain(
    const std::function<void(const char*, size_t)>& send) {
#ifdef __APPLE__
  if (waiting_for_permission_) {
    const auto permission = CheckPermission(false);
    if (permission == Permission::pending) return true;
    waiting_for_permission_ = false;
    if (permission == Permission::denied || !Open()) return false;
  }
#endif
#ifndef __OHOS__
  // An idle GUI ticks every 100 ms. Allow a little headroom while bounding
  // the time spent encoding/sending in any one tick.
  for (int i = 0; stream_ && i < 16; ++i) {
    auto* bytes = reinterpret_cast<char*>(frame_.data());
    const int got = SDL_GetAudioStreamData(
        stream_, bytes + filled_bytes_, sizeof(frame_) - filled_bytes_);
    if (got < 0) {
      error_ = SDL_GetError();
      Stop();
      return false;
    }
    filled_bytes_ += got;
    if (filled_bytes_ < static_cast<int>(sizeof(frame_))) break;
    filled_bytes_ = 0;
    send(bytes, sizeof(frame_));
  }
#endif
  return true;
}

void MicrophoneCapture::Stop() {
#ifdef __APPLE__
  waiting_for_permission_ = false;
#endif
  if (stream_) {
    SDL_DestroyAudioStream(stream_);
    stream_ = nullptr;
  }
  filled_bytes_ = 0;
}

}  // namespace crossdesk
