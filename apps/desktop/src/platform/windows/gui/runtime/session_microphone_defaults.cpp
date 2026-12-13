#include "session_microphone_defaults.h"

#include <algorithm>
#include <utility>

#include "audio_endpoint_defaults.h"
#include "rd_log.h"

namespace crossdesk {
namespace {
using namespace audio_defaults;
constexpr wchar_t kValue[] = L"SessionMicrophoneDefaults";
}  // namespace

void SessionMicrophoneDefaults::Recover() {
  snapshot_ = ReadSnapshot(kValue);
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
  auto devices = apartment.Devices();
  ComPtr<AudioPolicy> policy;
  if (!devices ||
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
    const auto cable = CableEndpointId(devices.Get(), eCapture);
    if (cable.empty()) return;
    if (snapshot_[0].empty()) {
      if (std::all_of(current.begin(), current.end(),
                      [&](const auto& id) { return id == cable; })) {
        selected_roles_.fill(true);
        return;
      }
      Snapshot before{cable, current[eConsole], current[eMultimedia], current[eCommunications]};
      if (!SaveSnapshot(kValue, before)) return;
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
