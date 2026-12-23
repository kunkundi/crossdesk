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
  // A pending recovery from an older process must not block this user's
  // outgoing microphone when there is no active incoming stream.
  status_ = MicrophoneInputStatus::ready;
}

MicrophoneInputStatus SessionMicrophoneDefaults::SetSharing(std::uint64_t generation) {
  if (generation_ == generation) {
    if (!generation && snapshot_[0].empty()) return MicrophoneInputStatus::ready;
    if (generation && !snapshot_[0].empty() && status_ == MicrophoneInputStatus::ready &&
        std::chrono::steady_clock::now() >= next_check_)
      Refresh();
    return status_;
  }
  // A replacement request can receive PCM before the next GUI tick.
  if (generation && !generation_ && !snapshot_[0].empty()) Refresh();
  const bool handover = generation_ && generation;
  generation_ = generation;
  if (!handover) selected_roles_.fill(false);
  status_ = MicrophoneInputStatus::ready;
  Refresh();
  return status_;
}

void SessionMicrophoneDefaults::Refresh() {
  if (!generation_ && snapshot_[0].empty()) return;
  next_check_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
  const bool observe = generation_ && std::ranges::all_of(
      selected_roles_, [](bool selected) { return selected; });
  if (observe && snapshot_[0].empty()) return;
  if (!observe) status_ = MicrophoneInputStatus::failed;
  Apartment apartment;
  auto devices = apartment.Devices();
  if (!devices) return;
  ComPtr<AudioPolicy> policy;
  if (!observe && FAILED(CoCreateInstance(__uuidof(PolicyConfigClient), nullptr, CLSCTX_ALL,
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

  if (generation_) {
    const auto cable = observe ? snapshot_[0] : CableEndpointId(devices.Get(), eCapture);
    if (cable.empty()) return;
    if (snapshot_[0].empty()) {
      if (std::all_of(current.begin(), current.end(),
                      [&](const auto& id) { return id == cable; })) {
        selected_roles_.fill(true);
        status_ = MicrophoneInputStatus::ready;
        return;
      }
      Snapshot before{cable, current[eConsole], current[eMultimedia], current[eCommunications]};
      if (!SaveSnapshot(kValue, before)) return;
      snapshot_ = std::move(before);
    }
    if (cable != snapshot_[0]) return;
    status_ = MicrophoneInputStatus::ready;
    bool changed = false;
    for (auto role : kRoles) {
      // Preserve an override per role, including across recovery if the
      // user subsequently selects the cable again.
      auto& previous = snapshot_[1 + role];
      if (current[role] != cable && (selected_roles_[role] || current[role] != previous)) {
        if (previous != cable) {
          previous = cable;
          changed = true;
        }
        selected_roles_[role] = true;
      }
      if (selected_roles_[role]) continue;
      selected_roles_[role] =
          current[role] == cable || SUCCEEDED(policy->SetDefaultEndpoint(cable.c_str(), role));
      if (!selected_roles_[role]) {
        status_ = MicrophoneInputStatus::failed;
        LOG_WARN(
            "Could not select VB-CABLE as the default recording device "
            "for role {}",
            static_cast<int>(role));
      }
    }
    if (changed && !SaveSnapshot(kValue, snapshot_))
      LOG_WARN("Cannot update saved microphone defaults");
    return;
  }

  bool restored = true;
  bool unavailable = false;
  for (auto role : kRoles) {
    const auto& previous = snapshot_[1 + role];
    // If the user picked another microphone while sharing, keep it.
    if (current[role] != snapshot_[0] || previous == current[role]) continue;
    ComPtr<IMMDevice> device;
    DWORD state = 0;
    if (FAILED(devices->GetDevice(previous.c_str(), &device)) ||
        FAILED(device->GetState(&state)) || state != DEVICE_STATE_ACTIVE) {
      LOG_WARN("Previous microphone unavailable for role {}", static_cast<int>(role));
      unavailable = true;
      continue;
    }
    if (FAILED(policy->SetDefaultEndpoint(previous.c_str(), role))) restored = false;
  }
  if (restored) {
    // Warn once if a device disappeared. Do not retain a stale snapshot
    // that might override a later choice when the device returns.
    status_ = unavailable ? MicrophoneInputStatus::failed : MicrophoneInputStatus::ready;
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kKey, kValue);
    snapshot_ = {};
  }
}
}  // namespace crossdesk
