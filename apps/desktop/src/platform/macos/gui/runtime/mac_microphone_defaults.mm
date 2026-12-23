#include "mac_microphone_defaults.h"

#include <CoreAudio/CoreAudio.h>
#include <dispatch/dispatch.h>

#include <atomic>
#include <chrono>

#include "rd_log.h"

namespace crossdesk {
namespace {
using Clock = std::chrono::steady_clock;
using Status = MicrophoneInputStatus;
constexpr auto kTimeout = std::chrono::seconds(1);
constexpr AudioObjectPropertyAddress kInput{kAudioHardwarePropertyDefaultInputDevice,
                                           kAudioObjectPropertyScopeGlobal,
                                           kAudioObjectPropertyElementMain};
const CFStringRef kCableUid = CFSTR("cn.crossdesk.microphone.device");

AudioDeviceID Resolve(CFStringRef uid) {
  const AudioObjectPropertyAddress address{kAudioHardwarePropertyTranslateUIDToDevice,
                                          kAudioObjectPropertyScopeGlobal,
                                          kAudioObjectPropertyElementMain};
  AudioDeviceID device = kAudioObjectUnknown;
  UInt32 size = sizeof(device);
  if (!uid || AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, sizeof(uid),
                                         &uid, &size, &device) != noErr)
    return kAudioObjectUnknown;
  return device;
}

template <typename T>
T Read(AudioObjectID device, AudioObjectPropertySelector selector,
       AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
  const AudioObjectPropertyAddress address{selector, scope, kAudioObjectPropertyElementMain};
  T value{};
  UInt32 size = sizeof(value);
  if (!device || AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, &value) != noErr)
    return {};
  return value;
}

AudioDeviceID Current() {
  return Read<AudioDeviceID>(kAudioObjectSystemObject, kInput.mSelector);
}

bool Available(AudioDeviceID device) {
  return Read<UInt32>(device, kAudioDevicePropertyDeviceIsAlive) &&
         Read<UInt32>(device, kAudioDevicePropertyDeviceCanBeDefaultDevice,
                      kAudioObjectPropertyScopeInput);
}

bool Select(AudioDeviceID expected, AudioDeviceID target) {
  Boolean writable = false;
  if (!Available(target) ||
      AudioObjectIsPropertySettable(kAudioObjectSystemObject, &kInput, &writable) != noErr ||
      !writable || Current() != expected)
    return false;
  const auto result = AudioObjectSetPropertyData(kAudioObjectSystemObject, &kInput, 0,
                                                 nullptr, sizeof(target), &target);
  if (result != noErr) LOG_WARN("Cannot set default microphone, OSStatus={}", result);
  return result == noErr;
}
}  // namespace

struct MacMicrophoneDefaults::Change {
  enum class Phase { selecting, selected, restoring };
  Phase phase = Phase::selecting;
  Clock::time_point deadline = Clock::now() + kTimeout;
  CFStringRef original = nullptr;
  std::shared_ptr<std::atomic<bool>> changed = std::make_shared<std::atomic<bool>>(false);
  AudioObjectPropertyListenerBlock listener = nullptr;

  bool Watch() {
    // Queued HAL notifications can outlive this change and the GUI.
    auto flag = changed;
    listener = ^(UInt32, const AudioObjectPropertyAddress*) { flag->store(true); };
    if (AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &kInput,
                                            dispatch_get_main_queue(), listener) == noErr)
      return true;
    listener = nullptr;
    return false;
  }

  ~Change() {
    if (listener)
      AudioObjectRemovePropertyListenerBlock(kAudioObjectSystemObject, &kInput,
                                             dispatch_get_main_queue(), listener);
    if (original) CFRelease(original);
  }
};

MacMicrophoneDefaults::MacMicrophoneDefaults() = default;
MacMicrophoneDefaults::~MacMicrophoneDefaults() = default;

bool MacMicrophoneDefaults::HasCrossDeskMicrophone() {
  return Resolve(kCableUid) != kAudioObjectUnknown;
}

MicrophoneInputStatus MacMicrophoneDefaults::SetSharing(std::uint64_t generation) {
  using Phase = Change::Phase;
  if (change_) {
    auto& change = *change_;
    if (change.phase == Phase::selected && generation == generation_ &&
        !change.changed->exchange(false))
      return Status::ready;

    const auto current = Current();
    const auto cable = Resolve(kCableUid);
    const auto previous = Resolve(change.original);
    if (change.phase == Phase::selecting && current && current == cable)
      change.phase = Phase::selected;
    if (change.phase == Phase::selected && current && current == cable) {
      // Two requests can hand over the same endpoint between GUI ticks.
      generation_ = generation;
      if (generation) return Status::ready;
      if (!Select(cable, previous)) {
        LOG_WARN("Cannot restore the previous default microphone");
        change_.reset();
        return Status::failed;
      }
      change.phase = Phase::restoring;
      change.deadline = Clock::now() + kTimeout;
      return Status::pending;
    }

    // A stop can race an asynchronous selection. Keep the baseline until
    // the write is observed, even when sharing has already stopped.
    if (!current || (change.phase == Phase::selecting && current == previous) ||
        (change.phase == Phase::restoring && current == cable)) {
      if (Clock::now() < change.deadline) return Status::pending;
      LOG_WARN("Default microphone change could not be confirmed");
      change_.reset();
      return Status::failed;
    }
    // Restoration completed or another input was selected. Do not take
    // ownership back for the rest of the same request.
    change_.reset();
  }

  if (generation == generation_) return Status::ready;
  generation_ = generation;
  if (!generation) return Status::ready;
  const auto current = Current();
  const auto cable = Resolve(kCableUid);
  if (current && current == cable) return Status::ready;
  auto change = std::make_unique<Change>();
  change->original = Read<CFStringRef>(current, kAudioDevicePropertyDeviceUID);
  if (!Available(current) || Resolve(change->original) != current || !change->Watch() ||
      !Select(current, cable)) {
    LOG_WARN("Cannot switch the default input to CrossDesk Microphone");
    return Status::failed;
  }
  change_ = std::move(change);
  return Status::pending;
}
}  // namespace crossdesk
