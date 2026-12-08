#include "speaker_capturer_wasapi.h"
#include "process_audio_loopback.h"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <string>
#include <utility>
#include <windows.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <wrl.h>

#include "rd_log.h"

#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

namespace crossdesk {

namespace {
using Microsoft::WRL::ComPtr;
constexpr GUID kMuteContext{0x4f93877b, 0xe30a, 0x4887, {0xb6, 0x19, 0xb1, 0xe2, 0xc4, 0x20, 0x8f, 0x04}};

class MuteObserver final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
    IAudioEndpointVolumeCallback, IMMNotificationClient> {
 public:
  HRESULT STDMETHODCALLTYPE OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA data) override {
    if (data && data->guidEventContext != kMuteContext && !data->bMuted)
      externally_unmuted = true;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
    if (flow == eRender && role == eConsole) default_changed = true;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
  std::atomic<bool> externally_unmuted{false};
  std::atomic<bool> default_changed{false};
};

class LocalOutputMute {
 public:
  bool Bind(ma_device_id& capture_id) {
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    initialized_com_ = SUCCEEDED(apartment);
    if (!initialized_com_ && apartment != RPC_E_CHANGED_MODE) return false;
    observer_ = Microsoft::WRL::Make<MuteObserver>();
    ComPtr<IMMDevice> endpoint;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&enumerator_))) ||
        !observer_ ||
        FAILED(enumerator_->RegisterEndpointNotificationCallback(observer_.Get())) ||
        FAILED(enumerator_->GetDefaultAudioEndpoint(eRender, eConsole, &endpoint))) return false;
    const auto id = DeviceId(endpoint.Get());
    if (id.empty() || id.size() >= std::size(capture_id.wasapi)) return false;
    std::copy_n(id.c_str(), id.size() + 1, capture_id.wasapi);
    return SUCCEEDED(endpoint->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                        reinterpret_cast<void**>(volume_.GetAddressOf())));
  }

  bool Apply() {
    observer_->externally_unmuted = false;
    if (FAILED(volume_->RegisterControlChangeNotify(observer_.Get()))) return false;
    observing_mute_ = true;
    BOOL muted = FALSE;
    if (FAILED(volume_->GetMute(&muted))) return false;
    if (muted) return true;
    const HRESULT result = volume_->SetMute(TRUE, &kMuteContext);
    owns_mute_ = result == S_OK;
    return SUCCEEDED(result);
  }

  bool StillDefault() const { return !observer_ || !observer_->default_changed; }

  void Restore() {
    if (!observing_mute_) return;
    // The physical endpoint may have been unplugged; never restore a different device.
    if (owns_mute_ && !observer_->externally_unmuted && FAILED(volume_->SetMute(FALSE, &kMuteContext)))
      LOG_WARN("Could not restore muted playback endpoint");
    volume_->UnregisterControlChangeNotify(observer_.Get());
    observing_mute_ = false;
    owns_mute_ = false;
  }

  void Close() {
    Restore();
    if (enumerator_ && observer_) enumerator_->UnregisterEndpointNotificationCallback(observer_.Get());
    volume_.Reset();
    enumerator_.Reset();
    observer_.Reset();
    if (std::exchange(initialized_com_, false)) CoUninitialize();
  }

 private:
  static std::wstring DeviceId(IMMDevice* device) {
    LPWSTR id = nullptr;
    if (FAILED(device->GetId(&id))) return {};
    std::wstring result(id);
    CoTaskMemFree(id);
    return result;
  }
  ComPtr<IMMDeviceEnumerator> enumerator_;
  ComPtr<IAudioEndpointVolume> volume_;
  ComPtr<MuteObserver> observer_;
  bool observing_mute_ = false;
  bool owns_mute_ = false;
  bool initialized_com_ = false;
};
}  // namespace

// Each attempt owns its device. A failed/old session must never uninitialize
// a device belonging to another capturer or reuse already released storage.
class SpeakerCapturerWasapi::Impl {
 public:
  ma_device device{};
  LocalOutputMute output;
  ma_device_id capture_id{};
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
  if (!impl_->callback) return -1;
  if (mute_local_output_ && InitEndpoint() != 0) {
    impl_->callback = nullptr;
    return -1;
  }
  return 0;
}

int SpeakerCapturerWasapi::InitEndpoint() {
  ma_device_config config = ma_device_config_init(ma_device_type_loopback);
  config.capture.pDeviceID =
      nullptr;  // Resolve the current default each attempt.
  if (mute_local_output_) {
    if (!impl_->output.Bind(impl_->capture_id)) {
      impl_->output.Close();
      LOG_WARN("Could not open default playback endpoint for local muting");
      return -1;
    }
    config.capture.pDeviceID = &impl_->capture_id;
    config.wasapi.noAutoStreamRouting = MA_TRUE;
  }
  config.capture.format = ma_format_s16;
  config.capture.channels = 1;
  config.sampleRate = 48000;
  config.pUserData = impl_;
  config.dataCallback = [](ma_device* device, void*, const void* input,
                           ma_uint32 frames) {
    auto* state = static_cast<Impl*>(device->pUserData);
    if (state && state->callback && input && frames > 0)
      state->callback((unsigned char*)input, frames * sizeof(int16_t), "audio");
  };
  ma_backend backends[] = {ma_backend_wasapi};
  const ma_result result =
      ma_device_init_ex(backends, 1, nullptr, &config, &impl_->device);
  if (result != MA_SUCCESS) {
    impl_->output.Close();
    impl_->callback = nullptr;
    LOG_ERROR("Failed to initialize WASAPI loopback device: {}",
              static_cast<int>(result));
    return -1;
  }
  impl_->initialized = true;
  return 0;
}

int SpeakerCapturerWasapi::Start() {
  if (!impl_->callback) return -1;
  if (IsRunning()) return 0;
  if (!impl_->initialized) {
    if (!mute_local_output_ && impl_->process_mix.Start(impl_->callback)) {
      LOG_INFO("WASAPI: capturing system playback across output devices");
      return 0;
    }
    if (InitEndpoint() != 0) return -1;
  }
  const ma_result result = ma_device_start(&impl_->device);
  if (result != MA_SUCCESS) {
    LOG_ERROR("Failed to start WASAPI loopback device: {}",
              static_cast<int>(result));
    Destroy();
    return -1;
  }
  if (mute_local_output_ && !impl_->output.Apply()) {
    LOG_WARN("Could not mute local playback endpoint");
    Destroy();
    return -1;
  }
  return 0;
}

int SpeakerCapturerWasapi::Stop() {
  impl_->process_mix.Stop();
  impl_->output.Restore();
  if (!impl_->initialized || !ma_device_is_started(&impl_->device)) return 0;
  const ma_result result = ma_device_stop(&impl_->device);
  if (result != MA_SUCCESS) {
    LOG_WARN("Failed to stop WASAPI loopback device: {}",
             static_cast<int>(result));
    return -1;
  }
  return 0;
}

int SpeakerCapturerWasapi::Destroy() {
  impl_->process_mix.Stop();
  impl_->output.Restore();
  if (impl_->initialized) {
    // ma_device_uninit also stops and drains the device callback thread.
    ma_device_uninit(&impl_->device);
    impl_->initialized = false;
  }
  impl_->output.Close();
  impl_->callback = nullptr;
  return 0;
}

bool SpeakerCapturerWasapi::IsRunning() const {
  return impl_->process_mix.IsRunning() ||
         (impl_->initialized && ma_device_is_started(&impl_->device) && impl_->output.StillDefault());
}
int SpeakerCapturerWasapi::Pause() { return Stop(); }
int SpeakerCapturerWasapi::Resume() { return Start(); }
}  // namespace crossdesk
