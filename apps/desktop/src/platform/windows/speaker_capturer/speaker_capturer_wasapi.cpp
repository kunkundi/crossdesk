#include "speaker_capturer_wasapi.h"
#include "playback_monitor.h"
#include "process_audio_loopback.h"

#include <system_audio_format.h>
#include <utility>

#include "rd_log.h"

#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

namespace crossdesk {

// Each attempt owns its device. A failed/old session must never uninitialize
// a device belonging to another capturer or reuse already released storage.
class SpeakerCapturerWasapi::Impl {
 public:
  ma_device device{};
  PlaybackMonitor output;
  bool initialized = false;
  ProcessAudioLoopback process_mix;
  speaker_data_cb callback;
};

SpeakerCapturerWasapi::SpeakerCapturerWasapi() : impl_(new Impl) {}
SpeakerCapturerWasapi::~SpeakerCapturerWasapi() {
  Destroy();
  delete impl_;
}

int SpeakerCapturerWasapi::Init(speaker_data_cb cb) {
  if (impl_->initialized || impl_->callback) return 0;
  impl_->callback = std::move(cb);
  return impl_->callback ? 0 : -1;
}

bool SpeakerCapturerWasapi::StartEndpoint() {
  ma_device_config config = ma_device_config_init(ma_device_type_loopback);
  // Reopening inside IMMNotificationClient can block MMDevice notification
  // delivery, including unregistration of the mute monitor during teardown.
  config.wasapi.noAutoStreamRouting = MA_TRUE;
  config.capture.format = ma_format_s16;
  // miniaudio remixes the native endpoint layout, duplicating mono if needed.
  config.capture.channels = system_audio::kChannels;
  config.sampleRate = system_audio::kSampleRate;
  config.pUserData = impl_;
  config.dataCallback = [](ma_device* device, void*, const void* input,
                           ma_uint32 frames) {
    auto* state = static_cast<Impl*>(device->pUserData);
    if (state && state->callback && input && frames > 0)
      state->callback((unsigned char*)input, size_t(frames) * system_audio::kBytesPerFrame, "audio");
  };
  ma_backend backends[] = {ma_backend_wasapi};
  const ma_result result =
      ma_device_init_ex(backends, 1, nullptr, &config, &impl_->device);
  if (result != MA_SUCCESS) {
    LOG_ERROR("Failed to initialize WASAPI loopback device: {}",
              static_cast<int>(result));
    return false;
  }
  impl_->initialized = true;
  const ma_result started = ma_device_start(&impl_->device);
  if (started != MA_SUCCESS) {
    LOG_ERROR("Failed to start WASAPI loopback device: {}", static_cast<int>(started));
    CloseEndpoint();
    return false;
  }
  return true;
}

void SpeakerCapturerWasapi::CloseEndpoint() {
  if (!impl_->initialized) return;
  // ma_device_uninit also stops and drains the device callback thread.
  ma_device_uninit(&impl_->device);
  impl_->initialized = false;
}

int SpeakerCapturerWasapi::Start() {
  if (!impl_->callback) return -1;
  if (IsRunning()) return 0;
  CloseEndpoint();
  // Process loopback also picks up audio routed to virtual mixers. Opt in only.
  if (capture_all_outputs_) {
    if (mute_local_output_ && !impl_->output.Start(true)) return -1;
    if (impl_->process_mix.Start(impl_->callback)) {
      LOG_INFO("WASAPI: capturing system playback across output devices");
      return 0;
    }
    LOG_WARN("WASAPI: cross-device capture unavailable, falling back to default output");
  }
  LOG_INFO("WASAPI: capturing the default playback device");
  if (!impl_->output.Start(mute_local_output_) || !StartEndpoint()) {
    impl_->output.Stop();
    return -1;
  }
  return 0;
}

bool SpeakerCapturerWasapi::RefreshCapture() {
  if (!impl_->initialized || !impl_->output.IsRunning() || !impl_->output.TakeDefaultChange())
    return IsRunning();
  // Keep the same mute ownership across route changes. Only the loopback
  // device is replaced, on the worker that owns its lifetime.
  LOG_INFO("WASAPI: reopening loopback after default playback device changed");
  CloseEndpoint();
  return StartEndpoint();
}

int SpeakerCapturerWasapi::Stop() {
  impl_->process_mix.Stop();
  CloseEndpoint();
  impl_->output.Stop();
  return 0;
}

int SpeakerCapturerWasapi::Destroy() {
  Stop();
  impl_->callback = nullptr;
  return 0;
}

bool SpeakerCapturerWasapi::IsRunning() const {
  if (impl_->process_mix.IsRunning()) return !mute_local_output_ || impl_->output.IsRunning();
  return impl_->output.IsRunning() && impl_->initialized && ma_device_is_started(&impl_->device);
}
int SpeakerCapturerWasapi::Pause() { return Stop(); }
int SpeakerCapturerWasapi::Resume() { return Start(); }
}  // namespace crossdesk
