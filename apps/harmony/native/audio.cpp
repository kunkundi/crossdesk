#include "audio.h"
#include <ohaudio/native_audiostreambuilder.h>
#include <algorithm>
#include <cstring>
#include <hilog/log.h>

namespace crossdesk::harmony {
bool MicrophoneInput::Start() {
  OH_AudioStreamBuilder* builder = nullptr;
  if (OH_AudioStreamBuilder_Create(&builder, AUDIOSTREAM_TYPE_CAPTURER) != AUDIOSTREAM_SUCCESS) return false;
  auto read = [](OH_AudioCapturer*, void* user, void* data, int32_t size) {
    if (size > 0) static_cast<MicrophoneInput*>(user)->Push(data, size);
  };
  const bool built = OH_AudioStreamBuilder_SetSamplingRate(builder, 48000) == AUDIOSTREAM_SUCCESS &&
      OH_AudioStreamBuilder_SetChannelCount(builder, 1) == AUDIOSTREAM_SUCCESS &&
      OH_AudioStreamBuilder_SetSampleFormat(builder, AUDIOSTREAM_SAMPLE_S16LE) == AUDIOSTREAM_SUCCESS &&
      OH_AudioStreamBuilder_SetCapturerInfo(builder, AUDIOSTREAM_SOURCE_TYPE_MIC) == AUDIOSTREAM_SUCCESS &&
      OH_AudioStreamBuilder_SetCapturerReadDataCallback(builder, read, this) == AUDIOSTREAM_SUCCESS &&
      OH_AudioStreamBuilder_GenerateCapturer(builder, &capturer_) == AUDIOSTREAM_SUCCESS;
  OH_AudioStreamBuilder_Destroy(builder);
  return built && OH_AudioCapturer_Start(capturer_) == AUDIOSTREAM_SUCCESS;
}
void MicrophoneInput::Stop() {
  if (!capturer_) return;
  OH_AudioCapturer_Stop(capturer_);
  OH_AudioCapturer_Release(capturer_);
  capturer_ = nullptr;
}

bool AudioPlayer::Start() {
  if (renderer_) {
    OH_AudioStream_State state;
    if (OH_AudioRenderer_GetCurrentState(renderer_, &state) == AUDIOSTREAM_SUCCESS &&
        state == AUDIOSTREAM_STATE_RUNNING) return true;
    Stop();
  }
  OH_AudioStreamBuilder* builder = nullptr;
  if (OH_AudioStreamBuilder_Create(&builder, AUDIOSTREAM_TYPE_RENDERER) != AUDIOSTREAM_SUCCESS) return false;
  OH_AudioStreamBuilder_SetSamplingRate(builder, system_audio::kSampleRate);
  OH_AudioStreamBuilder_SetChannelCount(builder, system_audio::kChannels);
  OH_AudioStreamBuilder_SetSampleFormat(builder, AUDIOSTREAM_SAMPLE_S16LE);
  OH_AudioStreamBuilder_SetEncodingType(builder, AUDIOSTREAM_ENCODING_TYPE_RAW);
  OH_AudioStreamBuilder_SetRendererInfo(builder, AUDIOSTREAM_USAGE_MUSIC);
  OH_AudioRenderer_Callbacks callbacks{};
  callbacks.OH_AudioRenderer_OnWriteData = [](OH_AudioRenderer*, void* user, void* buffer, int32_t length) {
    if (buffer && length > 0) static_cast<AudioPlayer*>(user)->Render(buffer, length);
    return 0;
  };
  callbacks.OH_AudioRenderer_OnError = [](OH_AudioRenderer*, void*, OH_AudioStream_Result error) {
    OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "CrossDesk", "Audio playback error: %{public}d", int(error));
    return 0;
  };
  OH_AudioStreamBuilder_SetRendererCallback(builder, callbacks, this);
  auto result = OH_AudioStreamBuilder_GenerateRenderer(builder, &renderer_);
  OH_AudioStreamBuilder_Destroy(builder);
  if (result != AUDIOSTREAM_SUCCESS || OH_AudioRenderer_Start(renderer_) != AUDIOSTREAM_SUCCESS) {
    Stop(); return false;
  }
  std::lock_guard lock(mutex_);
  accepting_ = true;
  return true;
}
void AudioPlayer::Stop() {
  uint64_t rendered;
  {
    std::lock_guard lock(mutex_);
    accepting_ = false;
    head_ = queued_ = 0;
    priming_ = true;
    rendered = rendered_bytes_;
    rendered_bytes_ = 0;
  }
  if (renderer_) {
    OH_AudioRenderer_Stop(renderer_);
    OH_AudioRenderer_Release(renderer_);
    renderer_ = nullptr;
  }
  if (rendered) OH_LOG_Print(LOG_APP, LOG_INFO, 0, "CrossDesk", "Audio playback stopped after %{public}llu PCM bytes", (unsigned long long)rendered);
}
void AudioPlayer::Push(const char* data, size_t size) {
  if (!data || !size || size > pcm_.size() || size % system_audio::kBytesPerFrame) return;
  std::lock_guard lock(mutex_);
  if (!accepting_) return;
  if (!queued_) first_input_ = std::chrono::steady_clock::now();
  const size_t tail = (head_ + queued_) % pcm_.size();
  const size_t first = std::min(size, pcm_.size() - tail);
  std::memcpy(pcm_.data() + tail, data, first);
  std::memcpy(pcm_.data(), data + first, size - first);
  queued_ += size;
  if (queued_ > pcm_.size()) {
    head_ = (head_ + queued_ - pcm_.size()) % pcm_.size();
    queued_ = pcm_.size();
  }
}

void AudioPlayer::Render(void* buffer, size_t size) {
  constexpr auto prebuffer = std::chrono::milliseconds(40);
  const size_t requested = size - size % system_audio::kBytesPerFrame;
  auto* output = static_cast<uint8_t*>(buffer);
  size_t count = 0;
  {
    std::lock_guard lock(mutex_);
    if (priming_ && queued_) {
      // Let an isolated short sound play even if no further PCM arrives.
      const size_t target = std::max<size_t>(prebuffer.count() * kBytesPerMs, requested);
      priming_ = queued_ < target && std::chrono::steady_clock::now() - first_input_ < prebuffer;
    }
    if (!priming_) {
      count = std::min(queued_, requested);
      const size_t first = std::min(count, pcm_.size() - head_);
      std::memcpy(output, pcm_.data() + head_, first);
      std::memcpy(output + first, pcm_.data(), count - first);
      head_ = (head_ + count) % pcm_.size();
      queued_ -= count;
      rendered_bytes_ += count;
      priming_ = count < requested;
    }
  }
  std::memset(output + count, 0, size - count);
}

}
