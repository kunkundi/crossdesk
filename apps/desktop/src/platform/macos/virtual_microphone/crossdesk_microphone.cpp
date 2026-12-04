// CrossDesk's Core Audio loopback device. HAL supplies mixed playback and
// requests microphone samples on the same 48 kHz device clock.
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CFPlugInCOM.h>
#include <mach/mach_time.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

namespace {
using Driver = AudioServerPlugInDriverRef;
using Address = AudioObjectPropertyAddress;
constexpr AudioObjectID kPlugin = kAudioObjectPlugInObject;
constexpr AudioObjectID kDevice = 2;
constexpr AudioObjectID kInput = 3;
constexpr AudioObjectID kOutput = 4;
constexpr Float64 kRate = 48000;
constexpr UInt32 kClockPeriod = 512;
constexpr size_t kRingSize = 32768;
const CFStringRef kDeviceUID = CFSTR("cn.crossdesk.microphone.device");
const CFStringRef kBundleID = CFSTR("cn.crossdesk.microphone.driver");
const CFStringRef kName = CFSTR("CrossDesk Microphone");
AudioServerPlugInHostRef host;
std::atomic<ULONG> references{0};
std::atomic<UInt32> running{0};
std::atomic<bool> inputActive{true}, outputActive{true};
UInt64 clockOrigin;
double ticksPerFrame;

// Index by the HAL sample time, so independent recorders get the same audio
// and readers outside the last contiguous write interval always get silence.
std::array<float, kRingSize> ring;
int64_t firstFrame = 0, endFrame = 0;
std::mutex ringMutex;
extern AudioServerPlugInDriverInterface interface;
AudioServerPlugInDriverInterface* interfacePtr = &interface;

AudioStreamBasicDescription Format() {
  return {kRate,
          kAudioFormatLinearPCM,
          kAudioFormatFlagsNativeFloatPacked,
          sizeof(float),
          1,
          sizeof(float),
          1,
          32,
          0};
}

struct Reply {
  void* data;
  UInt32 capacity;
  UInt32& size;

  template <typename T>
  OSStatus Value(const T& value) const {
    size = sizeof(T);
    if (data && capacity < size) return kAudioHardwareBadPropertySizeError;
    if (data) std::memcpy(data, &value, size);
    return noErr;
  }

  OSStatus String(CFStringRef value) const {
    auto result = Value(value);
    if (data && result == noErr) CFRetain(value);
    return result;
  }

  OSStatus List(const AudioObjectID* ids, UInt32 count) const {
    if (data) count = std::min<UInt32>(count, capacity / sizeof(AudioObjectID));
    size = count * sizeof(AudioObjectID);
    if (data && size) std::memcpy(data, ids, size);
    return noErr;
  }
};

OSStatus ReadProperty(AudioObjectID object, const Address& address,
                      UInt32 qualifierSize, const void* qualifier,
                      Reply reply) {
  if (object < kPlugin || object > kOutput) return kAudioHardwareBadObjectError;
  const bool stream = object == kInput || object == kOutput;
  const AudioClassID cls = stream              ? kAudioStreamClassID
                           : object == kDevice ? kAudioDeviceClassID
                                               : kAudioPlugInClassID;
  const auto scope = address.mScope;
  const auto selector = address.mSelector;
  switch (selector) {
    case kAudioObjectPropertyBaseClass:
      return reply.Value(AudioClassID(kAudioObjectClassID));
    case kAudioObjectPropertyClass:
      return reply.Value(cls);
    case kAudioObjectPropertyOwner:
      return reply.Value(stream ? kDevice
                         : object == kDevice
                             ? kPlugin
                             : AudioObjectID(kAudioObjectUnknown));
    case kAudioObjectPropertyName:
      return reply.String(kName);
    case kAudioObjectPropertyManufacturer:
      return reply.String(CFSTR("CrossDesk"));
    case kAudioObjectPropertyOwnedObjects:
    case kAudioDevicePropertyStreams:
    case kAudioPlugInPropertyDeviceList: {
      if ((selector == kAudioDevicePropertyStreams && object != kDevice) ||
          (selector == kAudioPlugInPropertyDeviceList && object != kPlugin))
        return kAudioHardwareUnknownPropertyError;
      AudioObjectID ids[2];
      UInt32 count = 0;
      AudioClassID filter = kAudioObjectClassID;
      if (selector == kAudioObjectPropertyOwnedObjects && qualifier &&
          qualifierSize == sizeof(filter))
        std::memcpy(&filter, qualifier, sizeof(filter));
      if (object == kPlugin &&
          (filter == kAudioObjectClassID || filter == kAudioDeviceClassID))
        ids[count++] = kDevice;
      if (object == kDevice &&
          (filter == kAudioObjectClassID || filter == kAudioStreamClassID)) {
        if (scope != kAudioObjectPropertyScopeOutput) ids[count++] = kInput;
        if (scope != kAudioObjectPropertyScopeInput) ids[count++] = kOutput;
      }
      return reply.List(ids, count);
    }
  }
  if (object == kPlugin) {
    switch (selector) {
      case kAudioPlugInPropertyBundleID:
        return reply.String(kBundleID);
      case kAudioPlugInPropertyResourceBundle:
        return reply.String(CFSTR(""));
      case kAudioPlugInPropertyBoxList:
      case kAudioPlugInPropertyClockDeviceList:
        return reply.List(nullptr, 0);
      case kAudioPlugInPropertyTranslateUIDToBox:
      case kAudioPlugInPropertyTranslateUIDToClockDevice:
        return reply.Value(AudioObjectID(kAudioObjectUnknown));
      case kAudioPlugInPropertyTranslateUIDToDevice: {
        if (!reply.data) return reply.Value(kDevice);
        if (!qualifier || qualifierSize != sizeof(CFStringRef))
          return kAudioHardwareBadPropertySizeError;
        auto uid = *static_cast<const CFStringRef*>(qualifier);
        return reply.Value(uid && CFEqual(uid, kDeviceUID)
                               ? kDevice
                               : AudioObjectID(kAudioObjectUnknown));
      }
    }
  }
  if (object == kDevice) {
    switch (selector) {
      case kAudioDevicePropertyDeviceUID:
        return reply.String(kDeviceUID);
      case kAudioDevicePropertyModelUID:
        return reply.String(CFSTR("cn.crossdesk.microphone.model"));
      case kAudioDevicePropertyTransportType:
        return reply.Value(UInt32(kAudioDeviceTransportTypeVirtual));
      case kAudioDevicePropertyDeviceIsAlive:
        return reply.Value(UInt32(1));
      case kAudioDevicePropertyDeviceIsRunning:
        return reply.Value(UInt32(running.load() != 0));
      case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        return reply.Value(UInt32(scope == kAudioObjectPropertyScopeInput));
      case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
      case kAudioDevicePropertyIsHidden:
      case kAudioDevicePropertyClockDomain:
      case kAudioDevicePropertySafetyOffset:
      case kAudioDevicePropertyLatency:
        return reply.Value(UInt32(0));
      case kAudioObjectPropertyControlList:
        return reply.List(nullptr, 0);
      case kAudioDevicePropertyRelatedDevices:
        return reply.List(&kDevice, 1);
      case kAudioDevicePropertyZeroTimeStampPeriod:
        return reply.Value(kClockPeriod);
      case kAudioDevicePropertyNominalSampleRate:
        return reply.Value(kRate);
      case kAudioDevicePropertyAvailableNominalSampleRates:
        return reply.Value(AudioValueRange{kRate, kRate});
    }
  }
  if (stream) {
    switch (selector) {
      case kAudioStreamPropertyDirection:
        return reply.Value(UInt32(object == kInput));
      case kAudioStreamPropertyStartingChannel:
        return reply.Value(UInt32(1));
      case kAudioStreamPropertyIsActive:
        return reply.Value(
            UInt32((object == kInput ? inputActive : outputActive).load()));
      case kAudioStreamPropertyLatency:
        return reply.Value(UInt32(0));
      case kAudioStreamPropertyTerminalType:
        return reply.Value(UInt32(object == kInput
                                      ? kAudioStreamTerminalTypeMicrophone
                                      : kAudioStreamTerminalTypeLine));
      case kAudioStreamPropertyPhysicalFormat:
      case kAudioStreamPropertyVirtualFormat:
        return reply.Value(Format());
      case kAudioStreamPropertyAvailablePhysicalFormats:
      case kAudioStreamPropertyAvailableVirtualFormats:
        return reply.Value(
            AudioStreamRangedDescription{Format(), {kRate, kRate}});
    }
  }
  return kAudioHardwareUnknownPropertyError;
}

using Arg = const AudioServerPlugInClientInfo*;
OSStatus Initialize(Driver, AudioServerPlugInHostRef owner) {
  host = owner;
  mach_timebase_info_data_t timebase{};
  mach_timebase_info(&timebase);
  ticksPerFrame = 1e9 * timebase.denom / (kRate * timebase.numer);
  clockOrigin = mach_absolute_time();
  return noErr;
}

ULONG AddRef(void*) { return ++references; }
ULONG Release(void*) { return --references; }
HRESULT Query(void*, REFIID uuid, LPVOID* result) {
  if (!result) return E_POINTER;
  CFUUIDRef id = CFUUIDCreateFromUUIDBytes(nullptr, uuid);
  bool supported = CFEqual(id, IUnknownUUID) ||
                   CFEqual(id, kAudioServerPlugInDriverInterfaceUUID);
  CFRelease(id);
  *result = supported ? &interfacePtr : nullptr;
  if (!supported) return E_NOINTERFACE;
  AddRef(nullptr);
  return S_OK;
}
OSStatus CreateDevice(Driver, CFDictionaryRef, Arg, AudioObjectID*) {
  return kAudioHardwareUnsupportedOperationError;
}
OSStatus DestroyDevice(Driver, AudioObjectID) {
  return kAudioHardwareUnsupportedOperationError;
}
OSStatus CheckDevice(AudioObjectID id) {
  return id == kDevice ? noErr : kAudioHardwareBadObjectError;
}
OSStatus ClientChanged(Driver, AudioObjectID id, Arg) {
  return CheckDevice(id);
}
OSStatus ConfigChange(Driver, AudioObjectID id, UInt64, void*) {
  return CheckDevice(id);
}

OSStatus PropertySize(Driver, AudioObjectID id, pid_t, const Address* address,
                      UInt32 qsize, const void* qualifier, UInt32* size) {
  if (!address || !size) return kAudioHardwareIllegalOperationError;
  return ReadProperty(id, *address, qsize, qualifier, {nullptr, 0, *size});
}
Boolean HasProperty(Driver driver, AudioObjectID id, pid_t pid,
                    const Address* address) {
  UInt32 ignored;
  return PropertySize(driver, id, pid, address, 0, nullptr, &ignored) == noErr;
}
OSStatus GetProperty(Driver, AudioObjectID id, pid_t, const Address* address,
                     UInt32 qsize, const void* qualifier, UInt32 capacity,
                     UInt32* size, void* data) {
  if (!address || !size || (!data && capacity))
    return kAudioHardwareIllegalOperationError;
  return ReadProperty(id, *address, qsize, qualifier, {data, capacity, *size});
}
OSStatus IsSettable(Driver driver, AudioObjectID id, pid_t pid,
                    const Address* address, Boolean* settable) {
  if (!settable || !HasProperty(driver, id, pid, address))
    return kAudioHardwareUnknownPropertyError;
  *settable = address->mSelector == kAudioStreamPropertyIsActive ||
              address->mSelector == kAudioDevicePropertyNominalSampleRate ||
              address->mSelector == kAudioStreamPropertyPhysicalFormat ||
              address->mSelector == kAudioStreamPropertyVirtualFormat;
  return noErr;
}
OSStatus SetProperty(Driver driver, AudioObjectID id, pid_t pid,
                     const Address* address, UInt32, const void*, UInt32 size,
                     const void* data) {
  Boolean settable = false;
  OSStatus err = IsSettable(driver, id, pid, address, &settable);
  if (err) return err;
  if (!settable || !data) return kAudioHardwareIllegalOperationError;
  if (address->mSelector == kAudioStreamPropertyIsActive) {
    if (size != sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
    const bool active = *static_cast<const UInt32*>(data) != 0;
    if ((id == kInput ? inputActive : outputActive).exchange(active) != active)
      host->PropertiesChanged(host, id, 1, address);
    return noErr;
  }
  if (address->mSelector == kAudioDevicePropertyNominalSampleRate) {
    if (size != sizeof(Float64)) return kAudioHardwareBadPropertySizeError;
    return *static_cast<const Float64*>(data) == kRate
               ? noErr
               : kAudioDeviceUnsupportedFormatError;
  }
  if (size != sizeof(AudioStreamBasicDescription))
    return kAudioHardwareBadPropertySizeError;
  auto format = Format();
  return std::memcmp(data, &format,
                     offsetof(AudioStreamBasicDescription, mReserved)) == 0
             ? noErr
             : kAudioDeviceUnsupportedFormatError;
}

OSStatus Start(Driver, AudioObjectID id, UInt32) {
  if (id != kDevice) return kAudioHardwareBadObjectError;
  std::lock_guard lock(ringMutex);
  if (running++ == 0) firstFrame = endFrame = 0;
  return noErr;
}
OSStatus Stop(Driver, AudioObjectID id, UInt32) {
  if (id != kDevice) return kAudioHardwareBadObjectError;
  std::lock_guard lock(ringMutex);
  if (!running) return kAudioHardwareIllegalOperationError;
  if (--running == 0) firstFrame = endFrame = 0;
  return noErr;
}
OSStatus Timestamp(Driver, AudioObjectID id, UInt32, Float64* sample,
                   UInt64* time, UInt64* seed) {
  if (id != kDevice) return kAudioHardwareBadObjectError;
  const UInt64 periods =
      (mach_absolute_time() - clockOrigin) / (ticksPerFrame * kClockPeriod);
  *sample = static_cast<Float64>(periods * kClockPeriod);
  *time = clockOrigin + static_cast<UInt64>(*sample * ticksPerFrame);
  *seed = 1;
  return noErr;
}
OSStatus WillDo(Driver, AudioObjectID id, UInt32, UInt32 op, Boolean* perform,
                Boolean* inPlace) {
  *perform = op == kAudioServerPlugInIOOperationReadInput ||
             op == kAudioServerPlugInIOOperationWriteMix;
  *inPlace = true;
  return CheckDevice(id);
}
OSStatus BracketIO(Driver, AudioObjectID id, UInt32, UInt32, UInt32,
                   const AudioServerPlugInIOCycleInfo*) {
  return CheckDevice(id);
}

OSStatus DoIO(Driver, AudioObjectID id, AudioObjectID stream, UInt32, UInt32 op,
              UInt32 count, const AudioServerPlugInIOCycleInfo* cycle,
              void* buffer, void*) {
  if (id != kDevice) return kAudioHardwareBadObjectError;
  const bool read = op == kAudioServerPlugInIOOperationReadInput;
  if ((read && stream != kInput) ||
      (!read &&
       (stream != kOutput || op != kAudioServerPlugInIOOperationWriteMix)))
    return kAudioHardwareUnsupportedOperationError;
  if (!buffer || !cycle || count > kRingSize)
    return kAudioHardwareBadPropertySizeError;
  auto samples = static_cast<float*>(buffer);
  if (read) std::fill_n(samples, count, 0.f);
  std::unique_lock lock(ringMutex, std::try_to_lock);
  if (!lock || !running) return noErr;
  if (read) {
    if (!inputActive) return noErr;
    const int64_t start = static_cast<int64_t>(cycle->mInputTime.mSampleTime);
    for (int64_t i = std::max(start, firstFrame);
         i < std::min(start + count, endFrame); ++i)
      samples[i - start] = ring[static_cast<size_t>(i) % kRingSize];
  } else {
    const int64_t start = static_cast<int64_t>(cycle->mOutputTime.mSampleTime);
    if (!outputActive || start != endFrame) firstFrame = start;
    endFrame = outputActive ? start + count : start;
    firstFrame =
        std::max(firstFrame, endFrame - static_cast<int64_t>(kRingSize));
    for (int64_t i = start; i < endFrame; ++i)
      ring[static_cast<size_t>(i) % kRingSize] = samples[i - start];
  }
  return noErr;
}

AudioServerPlugInDriverInterface interface = {
    nullptr,      Query,         AddRef,        Release,       Initialize,
    CreateDevice, DestroyDevice, ClientChanged, ClientChanged, ConfigChange,
    ConfigChange, HasProperty,   IsSettable,    PropertySize,  GetProperty,
    SetProperty,  Start,         Stop,          Timestamp,     WillDo,
    BracketIO,    DoIO,          BracketIO};
}  // namespace

extern "C" __attribute__((visibility("default"))) void*
CrossDeskMicrophoneFactory(CFAllocatorRef, CFUUIDRef type) {
  if (!type || !CFEqual(type, kAudioServerPlugInTypeUUID)) return nullptr;
  AddRef(nullptr);
  return &interfacePtr;
}
