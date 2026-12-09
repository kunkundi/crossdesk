#include "session_microphone_defaults.h"

#include <windows.h>

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>

#include <algorithm>
#include <string_view>
#include <utility>
#include <vector>

#include "rd_log.h"

namespace crossdesk {
namespace {
using Microsoft::WRL::ComPtr;
using Snapshot = std::array<std::wstring, 4>;
constexpr wchar_t kKey[] = L"Software\\CrossDesk";
constexpr wchar_t kValue[] = L"SessionMicrophoneDefaults";
constexpr ERole kRoles[] = {eConsole, eMultimedia, eCommunications};

// Windows exposes endpoint enumeration in MMDevice. Its desktop policy COM
// interface sets a default for one role; the SDK does not declare that
// interface.
struct DeviceShareMode;
struct __declspec(uuid("f8679f50-850a-41cf-9c72-430f290290c8")) AudioPolicy : IUnknown {
  virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX**) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX**) = 0;
  virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX*, WAVEFORMATEX*) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, INT64*, INT64*) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, INT64*) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, DeviceShareMode*) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, DeviceShareMode*) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, INT, REFPROPERTYKEY, PROPVARIANT*) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, INT, REFPROPERTYKEY, PROPVARIANT*) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR, ERole) = 0;
};
struct __declspec(uuid("870af99c-171d-4f9e-af0d-e63df40c2bc9")) PolicyConfigClient;

struct Apartment {
  HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  ~Apartment() {
    if (SUCCEEDED(result)) CoUninitialize();
  }
};

std::wstring DeviceId(IMMDevice* device) {
  LPWSTR id = nullptr;
  if (FAILED(device->GetId(&id))) return {};
  std::wstring value(id);
  CoTaskMemFree(id);
  return value;
}

std::wstring CableCaptureId(IMMDeviceEnumerator* devices) {
  ComPtr<IMMDeviceCollection> inputs;
  UINT count = 0;
  if (FAILED(devices->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &inputs)) ||
      FAILED(inputs->GetCount(&count)))
    return {};
  for (UINT i = 0; i < count; ++i) {
    ComPtr<IMMDevice> device;
    ComPtr<IPropertyStore> props;
    if (FAILED(inputs->Item(i, &device)) || FAILED(device->OpenPropertyStore(STGM_READ, &props)))
      continue;
    PROPVARIANT value{};
    props->GetValue(PKEY_DeviceInterface_FriendlyName, &value);
    bool cable =
        value.vt == VT_LPWSTR && std::wstring_view(value.pwszVal) == L"VB-Audio Virtual Cable";
    PropVariantClear(&value);
    if (!cable) {
      props->GetValue(PKEY_Device_FriendlyName, &value);
      cable = value.vt == VT_LPWSTR &&
              std::wstring_view(value.pwszVal).ends_with(L" (VB-Audio Virtual Cable)");
      PropVariantClear(&value);
    }
    if (cable) return DeviceId(device.Get());
  }
  return {};
}

bool SaveSnapshot(const Snapshot& snapshot) {
  std::wstring data;
  for (const auto& id : snapshot) {
    data.append(id);
    data.push_back(L'\0');
  }
  return RegSetKeyValueW(HKEY_CURRENT_USER, kKey, kValue, REG_MULTI_SZ, data.c_str(),
                         static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

Snapshot ReadSnapshot() {
  DWORD size = 0;
  if (RegGetValueW(HKEY_CURRENT_USER, kKey, kValue, RRF_RT_REG_MULTI_SZ, nullptr, nullptr, &size) !=
          ERROR_SUCCESS ||
      size < sizeof(wchar_t) || size > 128 * 1024)
    return {};
  std::vector<wchar_t> data(size / sizeof(wchar_t) + 1);
  if (RegGetValueW(HKEY_CURRENT_USER, kKey, kValue, RRF_RT_REG_MULTI_SZ, nullptr, data.data(),
                   &size) != ERROR_SUCCESS)
    return {};
  std::wstring_view remaining(data.data(), size / sizeof(wchar_t));
  Snapshot result;
  for (auto& id : result) {
    auto end = remaining.find(L'\0');
    if (end == 0 || end == remaining.npos) return {};
    id = remaining.substr(0, end);
    remaining.remove_prefix(end + 1);
  }
  return result;
}
}  // namespace

void SessionMicrophoneDefaults::Recover() {
  snapshot_ = ReadSnapshot();
  Refresh();
}

void SessionMicrophoneDefaults::SetConnected(bool connected) {
  if (connected_ == connected) return;
  if (connected && !snapshot_[0].empty()) Refresh();
  connected_ = connected;
  selected_roles_.fill(false);
  Refresh();
}

void SessionMicrophoneDefaults::Refresh() {
  if (connected_ ? std::ranges::all_of(selected_roles_, [](bool selected) { return selected; })
                 : snapshot_[0].empty())
    return;
  Apartment apartment;
  if (FAILED(apartment.result) && apartment.result != RPC_E_CHANGED_MODE) return;
  ComPtr<IMMDeviceEnumerator> devices;
  ComPtr<AudioPolicy> policy;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                              IID_PPV_ARGS(&devices))) ||
      FAILED(CoCreateInstance(__uuidof(PolicyConfigClient), nullptr, CLSCTX_ALL,
                              IID_PPV_ARGS(&policy))))
    return;

  // Capture all roles before the first write: Windows can move multimedia
  // together with the console default. Preserve each original endpoint ID.
  std::array<std::wstring, 3> current;
  for (auto role : kRoles) {
    ComPtr<IMMDevice> device;
    if (FAILED(devices->GetDefaultAudioEndpoint(eCapture, role, &device))) return;
    current[role] = DeviceId(device.Get());
    if (current[role].empty()) return;
  }

  if (connected_) {
    const auto cable = CableCaptureId(devices.Get());
    if (cable.empty()) return;
    if (snapshot_[0].empty()) {
      if (std::all_of(current.begin(), current.end(),
                      [&](const auto& id) { return id == cable; })) {
        selected_roles_.fill(true);
        return;
      }
      Snapshot before{cable, current[eConsole], current[eMultimedia], current[eCommunications]};
      if (!SaveSnapshot(before)) return;
      snapshot_ = std::move(before);
    }
    if (cable != snapshot_[0]) return;
    for (auto role : kRoles) {
      if (selected_roles_[role]) continue;
      selected_roles_[role] =
          current[role] == cable || SUCCEEDED(policy->SetDefaultEndpoint(cable.c_str(), role));
      if (!selected_roles_[role])
        LOG_WARN(
            "Could not select VB-CABLE as the default recording device "
            "for role {}",
            static_cast<int>(role));
    }
    return;
  }

  bool restored = true;
  for (auto role : kRoles) {
    const auto& previous = snapshot_[1 + role];
    // If the user picked another microphone during the session, keep it.
    if (current[role] == snapshot_[0] && previous != current[role] &&
        FAILED(policy->SetDefaultEndpoint(previous.c_str(), role)))
      restored = false;
  }
  if (restored) {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kKey, kValue);
    snapshot_ = {};
  }
}
}  // namespace crossdesk
