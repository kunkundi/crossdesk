#include "features/devices/microphone_capture.h"

#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_error.h>

#include <string_view>

#if defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/speaker_capturer/speaker_capturer_linux.h"
#endif

namespace crossdesk {
namespace {
constexpr int kMaxQueuedBytes = 48000 * sizeof(int16_t) / 4;
}  // namespace

MicrophoneCapture::MicrophoneCapture() = default;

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
  const char* name = SDL_GetCurrentAudioDriver();
  const std::string_view driver = name ? name : "";
  if (driver == "dummy") {
    error_ = "No audio recording device is available.";
    return false;
  }
  SDL_AudioSpec spec{};
  spec.freq = 48000;
  spec.channels = 1;
  spec.format = SDL_AUDIO_S16;
#ifdef __linux__
  if (driver == "pulseaudio" || driver == "pipewire") {
    stream_ = SDL_CreateAudioStream(&spec, &spec);
    if (!stream_) {
      error_ = SDL_GetError();
      return false;
    }
    pulse_capture_ = std::make_unique<SpeakerCapturerLinux>(
        SpeakerCapturerLinux::Input::microphone);
    pulse_capture_->Init([this](unsigned char* data, size_t size, const char*) {
      if (SDL_GetAudioStreamQueued(stream_) > kMaxQueuedBytes - static_cast<int>(size))
        SDL_ClearAudioStream(stream_);
      SDL_PutAudioStreamData(stream_, data, static_cast<int>(size));
    });
    if (pulse_capture_->Start() == 0) return true;
    Stop();
    if (driver == "pulseaudio") {
      error_ = "Cannot open the default PulseAudio microphone.";
      return false;
    }
    // Pure PipeWire sessions can still record through SDL's native backend.
  }
#endif
  stream_ = SDL_OpenAudioDeviceStream(
      SDL_AUDIO_DEVICE_DEFAULT_RECORDING, &spec,
      [](void*, SDL_AudioStream* stream, int, int available) {
        // The GUI can stall or sleep. Bound the live backlog on the capture
        // thread so resuming never transmits a long burst of stale speech.
        if (available > kMaxQueuedBytes) SDL_ClearAudioStream(stream);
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
#ifdef __linux__
  if (pulse_capture_ && !pulse_capture_->IsRunning()) {
    error_ = "The PulseAudio microphone disconnected.";
    Stop();
    return false;
  }
#endif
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
#if defined(__linux__) && !defined(__OHOS__)
  pulse_capture_.reset();  // Join the capture thread before releasing its PCM queue.
#endif
  if (stream_) {
    SDL_DestroyAudioStream(stream_);
    stream_ = nullptr;
  }
  filled_bytes_ = 0;
}

}  // namespace crossdesk
