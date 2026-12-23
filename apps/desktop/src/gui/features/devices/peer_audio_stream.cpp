#include "peer_audio_stream.h"

#include <SDL3/SDL_audio.h>

#include <algorithm>
#include <cstring>

namespace crossdesk {

PeerAudioStream::~PeerAudioStream() {
  // SDL waits for an in-flight get callback before destroying a bound stream.
  if (stream_) SDL_DestroyAudioStream(stream_);
}

bool PeerAudioStream::Open(uint32_t device) {
  SDL_AudioSpec spec{};
  spec.freq = system_audio::kSampleRate;
  spec.format = SDL_AUDIO_S16;
  spec.channels = system_audio::kChannels;
  stream_ = SDL_CreateAudioStream(&spec, &spec);
  if (!stream_) return false;
#ifndef __OHOS__
  if (!SDL_SetAudioStreamGetCallback(stream_, [](void* user, SDL_AudioStream*, int missing, int) {
        static_cast<PeerAudioStream*>(user)->OnGet(missing);
      }, this)) return false;
#endif
  return SDL_BindAudioStream(device, stream_);
}

#ifndef __OHOS__
bool PeerAudioStream::SubmitPending() {
  if (pending_bytes_ && !SDL_PutAudioStreamData(stream_, pending_.data(),
                                               static_cast<int>(pending_bytes_))) return false;
  pending_bytes_ = 0;
  priming_ = false;
  return true;
}

void PeerAudioStream::OnGet(int missing_bytes) {
  if (priming_) {
    // The device keeps requesting audio even when an isolated short sound is
    // the last packet. Release it by deadline and drain the resampler's tail.
    if (pending_bytes_ && std::chrono::steady_clock::now() - first_input_ >= kPrebuffer &&
        SubmitPending()) {
      SDL_FlushAudioStream(stream_);
    }
  } else if (missing_bytes > system_audio::kBytesPerFrame) {
    // The device actually requested unavailable PCM. An empty input queue
    // alone does not mean an underrun: SDL may already have fed the device.
    SDL_FlushAudioStream(stream_);
    priming_ = true;
  }
}
#endif

bool PeerAudioStream::Push(const char* data, size_t size) {
#ifdef __OHOS__
  // The OHAudio backend owns its 40 ms prebuffer and 200 ms playback queue.
  constexpr size_t max_bytes = 200 * system_audio::kBytesPerMs;
  const size_t length = std::min(size, max_bytes);
  return SDL_PutAudioStreamData(stream_, data + (size - length), static_cast<int>(length));
#else
  constexpr int max_bytes = 300 * kBytesPerMs;
  const int incoming = static_cast<int>(std::min<size_t>(size, max_bytes));
  data += size - incoming;

  if (!SDL_LockAudioStream(stream_)) return false;
  const int queued = SDL_GetAudioStreamQueued(stream_);
  bool ok = queued >= 0;
  if (ok && queued > max_bytes - incoming - static_cast<int>(pending_bytes_)) {
    ok = SDL_ClearAudioStream(stream_);
    pending_bytes_ = 0;
    priming_ = true;
  }

  // Keep the existing gentle catch-up for clock skew; restore normal speed
  // below 50 ms, including after a backlog reset.
  if (ok) {
    if (priming_ || queued <= 50 * kBytesPerMs) {
      if (SDL_GetAudioStreamFrequencyRatio(stream_) != 1.0f)
        SDL_SetAudioStreamFrequencyRatio(stream_, 1.0f);
    } else if (queued >= 100 * kBytesPerMs && SDL_GetAudioStreamFrequencyRatio(stream_) != 1.005f) {
      SDL_SetAudioStreamFrequencyRatio(stream_, 1.005f);
    }
    if (priming_ && pending_bytes_ + incoming < pending_.size()) {
      if (!pending_bytes_) first_input_ = std::chrono::steady_clock::now();
      std::memcpy(pending_.data() + pending_bytes_, data, incoming);
      pending_bytes_ += incoming;
    } else {
      ok = (!priming_ || SubmitPending()) && SDL_PutAudioStreamData(stream_, data, incoming);
    }
  }
  SDL_UnlockAudioStream(stream_);
  return ok;
#endif
}

}  // namespace crossdesk
