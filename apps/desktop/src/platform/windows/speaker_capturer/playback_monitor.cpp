#include "playback_monitor.h"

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
// Notification callbacks may outlive unregistration. They only signal the
// workers and never touch a device or wait for another callback.
struct PlaybackChanges {
  Microsoft::WRL::Wrappers::Event refresh{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
  std::atomic<bool> devices_changed{false};
  std::atomic<bool> default_changed{false};
};

namespace {
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
using ClassicCom = Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>;

constexpr GUID kMuteContext{
    0x4f93877b, 0xe30a, 0x4887, {0xb6, 0x19, 0xb1, 0xe2, 0xc4, 0x20, 0x8f, 0x04}};

class VolumeObserver final
    : public Microsoft::WRL::RuntimeClass<ClassicCom, IAudioEndpointVolumeCallback> {
 public:
  HRESULT STDMETHODCALLTYPE OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA data) override {
    if (data && data->guidEventContext != kMuteContext && !data->bMuted) {
      externally_unmuted = true;
      SetEvent(changes->refresh.Get());
    }
    return S_OK;
  }
  std::shared_ptr<PlaybackChanges> changes;
  std::atomic<bool> externally_unmuted{false};
};

class MutedEndpoint {
 public:
  HRESULT Bind(IMMDevice* device, const std::shared_ptr<PlaybackChanges>& changes) {
    HRESULT hr = device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                  reinterpret_cast<void**>(volume_.GetAddressOf()));
    if (FAILED(hr)) return hr;
    observer_ = Make<VolumeObserver>();
    if (!observer_) return E_OUTOFMEMORY;
    observer_->changes = changes;
    hr = volume_->RegisterControlChangeNotify(observer_.Get());
    if (FAILED(hr)) return hr;
    observing_ = true;
    return EnsureMuted();
  }

  HRESULT EnsureMuted() {
    // An external unmute ends our previous ownership. Only restore a mute
    // we actually applied, even if the user muted again before this refresh.
    if (observer_->externally_unmuted.exchange(false)) owns_mute_ = false;
    BOOL muted = FALSE;
    HRESULT hr = volume_->GetMute(&muted);
    if (FAILED(hr) || muted) return hr;
    hr = volume_->SetMute(TRUE, &kMuteContext);
    owns_mute_ = hr == S_OK;
    return hr;
  }

  bool Bound() const { return observing_; }
  bool NeedsMute() const { return observing_ && observer_->externally_unmuted; }
  IAudioEndpointVolume* Volume() const { return volume_.Get(); }

  // A disconnected endpoint can reject SetMute. Keep ownership by ID until it
  // returns, so a persisted mute is still restored when listening ends.
  bool Release() {
    if (NeedsMute()) owns_mute_ = false;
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
  std::shared_ptr<PlaybackChanges> changes;
  HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return Signal(); }
  HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return Signal(); }
  HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return Signal(); }
  HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
    // miniaudio opens the eConsole render device for default loopback.
    if (flow == eRender && role == eConsole) {
      changes->default_changed = true;
      return Signal();
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override {
    return S_OK;
  }

 private:
  HRESULT Signal() {
    changes->devices_changed = true;
    SetEvent(changes->refresh.Get());
    return S_OK;
  }
};

using Endpoints = std::map<std::wstring, MutedEndpoint>;

// Windows normally unmutes the default output on a volume key press. Waiting
// for OnNotify to undo that can let a short burst of sound through. Handle
// just these two keys on the monitor thread and keep the device's mute bit.
class VolumeKeys {
 public:
  ~VolumeKeys() { SetTarget(nullptr); }

  void Update(IMMDeviceEnumerator* devices, const Endpoints& endpoints) {
    IAudioEndpointVolume* target = nullptr;
    ComPtr<IMMDevice> device;
    LPWSTR id = nullptr;
    if (SUCCEEDED(devices->GetDefaultAudioEndpoint(eRender, eConsole, &device)) &&
        SUCCEEDED(device->GetId(&id))) {
      // Leave unmonitored outputs (including VB-CABLE) to Windows.
      auto it = endpoints.find(id);
      CoTaskMemFree(id);
      if (it != endpoints.end()) target = it->second.Volume();
    }
    SetTarget(target);
  }

  void HandleKey() {
    MSG message{};
    if (!PeekMessageW(&message, nullptr, WM_HOTKEY, WM_HOTKEY, PM_REMOVE) || !volume_) return;
    HRESULT hr = S_OK;
    if (message.wParam == VK_VOLUME_UP && up_) hr = volume_->VolumeStepUp(nullptr);
    if (message.wParam == VK_VOLUME_DOWN && down_) hr = volume_->VolumeStepDown(nullptr);
    if (FAILED(hr))
      LOG_WARN("Could not adjust muted playback volume, hr=0x{:08X}", static_cast<uint32_t>(hr));
  }

 private:
  void SetTarget(IAudioEndpointVolume* target) {
    volume_ = target;
    UpdateKey(VK_VOLUME_UP, up_);
    UpdateKey(VK_VOLUME_DOWN, down_);
  }

  void UpdateKey(int key, bool& registered) {
    if (volume_ && !registered) {
      registered = RegisterHotKey(nullptr, key, 0, key) != FALSE;
      if (!registered)
        LOG_WARN("Could not register volume key 0x{:X}, error={}", key, GetLastError());
    } else if (!volume_ && registered) {
      UnregisterHotKey(nullptr, key);
      registered = false;
    }
  }

  ComPtr<IAudioEndpointVolume> volume_;
  bool up_ = false;
  bool down_ = false;
};

HRESULT RefreshEndpoints(IMMDeviceEnumerator* devices, Endpoints& endpoints,
                         const std::shared_ptr<PlaybackChanges>& changes) {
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
    if (endpoint.Bound() && SUCCEEDED(endpoint.EnsureMuted())) continue;
    // Removal and reactivation can coalesce into one change notification.
    endpoint.Release();
    hr = endpoint.Bind(device.Get(), changes);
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

HRESULT MonitorOutputs(HANDLE stop, bool mute, const std::shared_ptr<PlaybackChanges>& changes,
                       std::promise<bool>& started, std::atomic<bool>& running) {
  ComPtr<IMMDeviceEnumerator> devices;
  HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&devices));
  if (FAILED(hr)) return hr;
  auto observer = Make<DeviceObserver>();
  if (!observer) return E_OUTOFMEMORY;
  observer->changes = changes;
  hr = devices->RegisterEndpointNotificationCallback(observer.Get());
  if (FAILED(hr)) return hr;

  Endpoints endpoints;
  if (mute) hr = RefreshEndpoints(devices.Get(), endpoints, changes);
  if (SUCCEEDED(hr)) {
    VolumeKeys keys;
    if (mute) keys.Update(devices.Get(), endpoints);
    running = true;
    started.set_value(true);
    const HANDLE events[]{stop, changes->refresh.Get()};
    DWORD wait;
    for (;;) {
      wait = MsgWaitForMultipleObjectsEx(2, events, INFINITE, QS_HOTKEY, MWMO_INPUTAVAILABLE);
      if (wait == WAIT_OBJECT_0 + 2) {
        keys.HandleKey();
        continue;
      }
      if (wait != WAIT_OBJECT_0 + 1) break;
      if (!mute) continue;
      // Re-mute the affected output before any slow device enumeration.
      // A disappearing device may also need rebinding by ID.
      bool refresh = changes->devices_changed.exchange(false);
      for (auto& [id, endpoint] : endpoints) {
        if (endpoint.NeedsMute() && FAILED(endpoint.EnsureMuted())) refresh = true;
      }
      if (refresh) {
        hr = RefreshEndpoints(devices.Get(), endpoints, changes);
        if (FAILED(hr)) break;
        keys.Update(devices.Get(), endpoints);
      }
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

bool PlaybackMonitor::Start(bool mute) {
  if (IsRunning()) return true;
  Stop();
  stop_.Attach(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  changes_ = std::make_shared<PlaybackChanges>();
  if (!stop_.IsValid() || !changes_->refresh.IsValid()) return false;
  std::promise<bool> started;
  auto ready = started.get_future();
  worker_ = std::thread([this, mute, started = std::move(started)]() mutable {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr)) {
      hr = MonitorOutputs(stop_.Get(), mute, changes_, started, running_);
      CoUninitialize();
    }
    if (FAILED(hr))
      LOG_WARN("Could not monitor playback devices, hr=0x{:08X}", static_cast<uint32_t>(hr));
    if (!running_.exchange(false)) started.set_value(false);
  });
  if (ready.get()) return true;
  Stop();
  return false;
}

bool PlaybackMonitor::TakeDefaultChange() {
  return changes_ && changes_->default_changed.exchange(false);
}

void PlaybackMonitor::Stop() {
  if (worker_.joinable()) {
    SetEvent(stop_.Get());
    worker_.join();
  }
  stop_.Close();
  changes_.reset();
}
}  // namespace crossdesk
