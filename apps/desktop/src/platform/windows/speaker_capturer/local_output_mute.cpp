#include "local_output_mute.h"

#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <wrl.h>

#include <future>
#include <map>
#include <set>
#include <string>

#include "../vb_cable_endpoint.h"
#include "rd_log.h"

namespace crossdesk {
namespace {
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
using Microsoft::WRL::Wrappers::Event;
using ClassicCom = Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>;

constexpr GUID kMuteContext{
    0x4f93877b, 0xe30a, 0x4887, {0xb6, 0x19, 0xb1, 0xe2, 0xc4, 0x20, 0x8f, 0x04}};

class VolumeObserver final
    : public Microsoft::WRL::RuntimeClass<ClassicCom, IAudioEndpointVolumeCallback> {
 public:
  HRESULT STDMETHODCALLTYPE OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA data) override {
    if (data && data->guidEventContext != kMuteContext && !data->bMuted) externally_unmuted = true;
    return S_OK;
  }
  std::atomic<bool> externally_unmuted{false};
};

class MutedEndpoint {
 public:
  HRESULT Bind(IMMDevice* device) {
    HRESULT hr = device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                  reinterpret_cast<void**>(volume_.GetAddressOf()));
    if (FAILED(hr)) return hr;
    observer_ = Make<VolumeObserver>();
    if (!observer_) return E_OUTOFMEMORY;
    hr = volume_->RegisterControlChangeNotify(observer_.Get());
    if (FAILED(hr)) return hr;
    observing_ = true;
    BOOL muted = FALSE;
    hr = volume_->GetMute(&muted);
    if (FAILED(hr) || muted) return hr;
    hr = volume_->SetMute(TRUE, &kMuteContext);
    owns_mute_ = hr == S_OK;
    return hr;
  }

  bool Available() const {
    // Removal and reactivation can coalesce into one change notification.
    BOOL muted = FALSE;
    return volume_ && SUCCEEDED(volume_->GetMute(&muted));
  }

  // A disconnected endpoint can reject SetMute. Keep ownership by ID until it
  // returns, so a persisted mute is still restored when listening ends.
  bool Release() {
    if (observing_ && observer_->externally_unmuted) owns_mute_ = false;
    if (volume_ && owns_mute_ && SUCCEEDED(volume_->SetMute(FALSE, &kMuteContext)))
      owns_mute_ = false;
    if (observing_) volume_->UnregisterControlChangeNotify(observer_.Get());
    observing_ = false;
    observer_.Reset();
    volume_.Reset();
    return !owns_mute_;
  }

 private:
  ComPtr<IAudioEndpointVolume> volume_;
  ComPtr<VolumeObserver> observer_;
  bool observing_ = false;
  bool owns_mute_ = false;
};

class DeviceObserver final
    : public Microsoft::WRL::RuntimeClass<ClassicCom, IMMNotificationClient> {
 public:
  Event changed{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
  HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return Signal(); }
  HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return Signal(); }
  HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return Signal(); }
  HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow, ERole, LPCWSTR) override {
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override {
    return S_OK;
  }

 private:
  HRESULT Signal() {
    SetEvent(changed.Get());
    return S_OK;
  }
};

using Endpoints = std::map<std::wstring, MutedEndpoint>;

HRESULT RefreshEndpoints(IMMDeviceEnumerator* devices, Endpoints& endpoints) {
  ComPtr<IMMDeviceCollection> outputs;
  HRESULT hr = devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &outputs);
  if (FAILED(hr)) return hr;
  UINT count = 0;
  hr = outputs->GetCount(&count);
  if (FAILED(hr)) return hr;

  std::set<std::wstring> active;
  for (UINT i = 0; i < count; ++i) {
    ComPtr<IMMDevice> device;
    hr = outputs->Item(i, &device);
    if (FAILED(hr)) return hr;
    // CrossDesk injects the remote microphone through VB-CABLE's render side.
    if (IsVbCableEndpoint(device.Get())) continue;
    LPWSTR raw_id = nullptr;
    hr = device->GetId(&raw_id);
    if (FAILED(hr)) return hr;
    const std::wstring id(raw_id);
    CoTaskMemFree(raw_id);
    active.insert(id);
    auto& endpoint = endpoints[id];
    if (endpoint.Available()) continue;
    endpoint.Release();
    hr = endpoint.Bind(device.Get());
    if (FAILED(hr)) return hr;
  }
  for (auto it = endpoints.begin(); it != endpoints.end();) {
    if (!active.count(it->first) && it->second.Release())
      it = endpoints.erase(it);
    else
      ++it;
  }
  return S_OK;
}

HRESULT MonitorOutputs(HANDLE stop, std::promise<bool>& started, std::atomic<bool>& running) {
  ComPtr<IMMDeviceEnumerator> devices;
  HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&devices));
  if (FAILED(hr)) return hr;
  auto observer = Make<DeviceObserver>();
  if (!observer || !observer->changed.IsValid()) return E_OUTOFMEMORY;
  hr = devices->RegisterEndpointNotificationCallback(observer.Get());
  if (FAILED(hr)) return hr;

  Endpoints endpoints;
  hr = RefreshEndpoints(devices.Get(), endpoints);
  if (SUCCEEDED(hr)) {
    running = true;
    started.set_value(true);
    const HANDLE events[]{stop, observer->changed.Get()};
    DWORD wait;
    while ((wait = WaitForMultipleObjects(2, events, FALSE, INFINITE)) == WAIT_OBJECT_0 + 1) {
      hr = RefreshEndpoints(devices.Get(), endpoints);
      if (FAILED(hr)) break;
    }
    if (wait == WAIT_FAILED) hr = HRESULT_FROM_WIN32(GetLastError());
  }
  devices->UnregisterEndpointNotificationCallback(observer.Get());
  for (auto& entry : endpoints) {
    if (!entry.second.Release()) LOG_WARN("Could not restore a muted playback endpoint");
  }
  return hr;
}
}  // namespace

bool LocalOutputMute::Start() {
  if (IsRunning()) return true;
  Stop();
  stop_.Attach(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (!stop_.IsValid()) return false;
  std::promise<bool> started;
  auto ready = started.get_future();
  worker_ = std::thread([this, started = std::move(started)]() mutable {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr)) {
      hr = MonitorOutputs(stop_.Get(), started, running_);
      CoUninitialize();
    }
    if (FAILED(hr))
      LOG_WARN("Could not manage local output muting, hr=0x{:08X}", static_cast<uint32_t>(hr));
    if (!running_.exchange(false)) started.set_value(false);
  });
  if (ready.get()) return true;
  Stop();
  return false;
}

void LocalOutputMute::Stop() {
  if (worker_.joinable()) {
    SetEvent(stop_.Get());
    worker_.join();
  }
  stop_.Close();
}
}  // namespace crossdesk
