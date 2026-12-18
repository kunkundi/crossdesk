// CrossDesk Camera: CoreMediaIO DAL virtual camera plugin for macOS.
// Modeled on the public CoreMediaIO DAL plugin vtable contract (see
// apps/desktop/resources/macos/VCAM_ATTRIBUTION.txt for attribution).
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreMediaIO/CMIOHardwarePlugIn.h>
#include <CoreMediaIO/CMIOSampleBuffer.h>
#include <CoreVideo/CoreVideo.h>
#include <IOKit/audio/IOAudioTypes.h>
#include <mach/mach_time.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "platform/windows/virtual_camera/vcam_protocol.h"

extern "C" CMIOHardwarePlugInRef CrossDeskPlugInRef();

namespace {

using namespace crossdesk::vcam;

constexpr uint32_t kWidth = kWireWidth;
constexpr uint32_t kHeight = kWireHeight;
constexpr size_t kNv12Bytes = kWireFrameBytes;
constexpr size_t kBgraBytes = size_t(kWidth) * kHeight * 4;
constexpr double kFps = 30.0;

std::string SocketPath() {
  return "/tmp/crossdesk-vcam-" + std::to_string(getuid()) + ".sock";
}

class VcamSocketClient {
 public:
  VcamSocketClient() {
    black_.assign(kNv12Bytes, 0);
    for (size_t i = 0; i < size_t(kWidth) * kHeight; ++i) black_[i] = 16;
    for (size_t i = size_t(kWidth) * kHeight; i < black_.size(); ++i)
      black_[i] = 128;
  }
  ~VcamSocketClient() { Stop(); }

  void Start() {
    if (running_.exchange(true)) return;
    thread_ = std::thread([this] { Run(); });
  }
  void Stop() {
    if (!running_.exchange(false)) {
      if (thread_.joinable()) thread_.join();
      return;
    }
    if (thread_.joinable()) thread_.join();
  }
  void Snapshot(uint8_t* out) {
    std::lock_guard lock(mutex_);
    std::memcpy(out, has_frame_ ? latest_.data() : black_.data(), kNv12Bytes);
  }

 private:
  bool RecvExact(int fd, void* data, size_t bytes) {
    auto* cursor = static_cast<uint8_t*>(data);
    size_t done = 0;
    while (done < bytes && running_.load()) {
      const ssize_t got = recv(fd, cursor + done, bytes - done, 0);
      if (got > 0) {
        done += static_cast<size_t>(got);
        continue;
      }
      if (got < 0 && errno == EINTR) continue;
      return false;
    }
    return done == bytes;
  }
  bool SendExact(int fd, const void* data, size_t bytes) {
    const auto* cursor = static_cast<const uint8_t*>(data);
    size_t done = 0;
    while (done < bytes && running_.load()) {
      const ssize_t sent = send(fd, cursor + done, bytes - done, 0);
      if (sent > 0) {
        done += static_cast<size_t>(sent);
        continue;
      }
      if (sent < 0 && errno == EINTR) continue;
      return false;
    }
    return done == bytes;
  }
  int Connect() {
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    timeval recv_timeout{0, 200 * 1000};
    timeval send_timeout{0, 500 * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &recv_timeout, sizeof(recv_timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout));
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const std::string path = SocketPath();
    if (path.size() >= sizeof(address.sun_path)) {
      close(fd);
      return -1;
    }
    std::strncpy(address.sun_path, path.c_str(), sizeof(address.sun_path) - 1);
    if (connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
      close(fd);
      return -1;
    }
    return fd;
  }
  void Run() {
    std::vector<uint8_t> payload;
    while (running_.load()) {
      const int fd = Connect();
      if (fd < 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        continue;
      }
      while (running_.load()) {
        const uint32_t request = kMagicRequest;
        if (!SendExact(fd, &request, sizeof(request))) break;
        FrameHeader header{};
        if (!RecvExact(fd, &header, sizeof(header))) break;
        if (header.magic != kMagicFrame ||
            header.version != kProtocolVersion ||
            header.byte_length > kMaxPayloadBytes)
          break;
        if ((header.flags & kFlagFrameValid) && header.byte_length) {
          payload.resize(header.byte_length);
          if (!RecvExact(fd, payload.data(), header.byte_length)) break;
          if (IsValidFrameHeader(header)) {
            std::lock_guard lock(mutex_);
            latest_ = payload;
            has_frame_ = true;
          }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
      }
      close(fd);
      if (running_.load())
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }

  std::atomic<bool> running_{false};
  std::thread thread_;
  std::mutex mutex_;
  std::vector<uint8_t> black_;
  std::vector<uint8_t> latest_;
  bool has_frame_ = false;
};

void Nv12ToBgra(const uint8_t* nv12, uint8_t* dst, size_t stride) {
  const uint8_t* y_plane = nv12;
  const uint8_t* uv_plane = nv12 + size_t(kWidth) * kHeight;
  for (uint32_t row = 0; row < kHeight; ++row) {
    const uint8_t* y_row = y_plane + size_t(row) * kWidth;
    const uint8_t* uv_row = uv_plane + size_t(row / 2) * kWidth;
    uint8_t* out = dst + size_t(row) * stride;
    for (uint32_t col = 0; col < kWidth; ++col) {
      const int c = int(y_row[col]) - 16;
      const int d = int(uv_row[col & ~uint32_t(1)]) - 128;
      const int e = int(uv_row[(col & ~uint32_t(1)) + 1]) - 128;
      const int r = std::clamp((298 * c + 409 * e + 128) >> 8, 0, 255);
      const int g = std::clamp((298 * c - 100 * d - 208 * e + 128) >> 8, 0, 255);
      const int b = std::clamp((298 * c + 516 * d + 128) >> 8, 0, 255);
      out[col * 4 + 0] = static_cast<uint8_t>(b);
      out[col * 4 + 1] = static_cast<uint8_t>(g);
      out[col * 4 + 2] = static_cast<uint8_t>(r);
      out[col * 4 + 3] = 255;
    }
  }
}

enum class ObjectKind { kNone, kPlugin, kDevice, kStream };

struct StreamState {
  CMIOObjectID object_id = 0;
  CMIOObjectID device_id = 0;
  std::mutex mutex;
  CMSimpleQueueRef queue = nullptr;
  CMIODeviceStreamQueueAlteredProc altered_proc = nullptr;
  void* altered_ref = nullptr;
  CFTypeRef clock = nullptr;
  CMVideoFormatDescriptionRef format = nullptr;
  bool default_suppressed = false;
  std::atomic<bool> serving{false};
  std::atomic<bool> client_started{false};
  std::thread thread;
  VcamSocketClient client;
  uint64_t first_frame_time = 0;
  UInt64 sequence_number = 0;
  std::vector<uint8_t> nv12;

  ~StreamState() {
    StopServing();
    StopClient();
    if (clock) {
      CMIOStreamClockInvalidate(clock);
      CFRelease(clock);
      clock = nullptr;
    }
    if (format) {
      CFRelease(format);
      format = nullptr;
    }
    if (queue) {
      CFRelease(queue);
      queue = nullptr;
    }
  }

  void StartClient() {
    if (client_started.exchange(true)) return;
    client.Start();
  }
  void StopClient() {
    if (!client_started.exchange(false)) return;
    client.Stop();
  }

  void StartServing() {
    std::lock_guard lock(mutex);
    if (serving.exchange(true)) return;
    StartClient();
    first_frame_time = 0;
    thread = std::thread([this] { StreamLoop(); });
  }
  void StopServing() {
    const bool was = serving.exchange(false);
    if (thread.joinable() && std::this_thread::get_id() != thread.get_id())
      thread.join();
  }
  void Stop() {
    StopServing();
    StopClient();
  }

  CMVideoFormatDescriptionRef GetFormatRetained() {
    std::lock_guard lock(mutex);
    if (!format) {
      CVPixelBufferRef pixel = nullptr;
      if (CVPixelBufferCreate(kCFAllocatorDefault, kWidth, kHeight,
                              kCVPixelFormatType_32BGRA, nullptr, &pixel) ==
              kCVReturnSuccess &&
          pixel) {
        CMVideoFormatDescriptionCreateForImageBuffer(kCFAllocatorDefault, pixel,
                                                     &format);
        CVPixelBufferRelease(pixel);
      }
    }
    if (format) CFRetain(format);
    return format;
  }

  CMSimpleQueueRef CopyQueue(CMIODeviceStreamQueueAlteredProc proc,
                             void* ref) {
    std::lock_guard lock(mutex);
    altered_proc = proc;
    altered_ref = ref;
    if (!queue) {
      CMSimpleQueueCreate(kCFAllocatorDefault, 30, &queue);
    }
    if (queue) CFRetain(queue);
    return queue;
  }

  void StreamLoop() {
    while (serving.load()) {
      FillFrame();
      for (int i = 0; i < 4 && serving.load(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
  }

  void FillFrame() {
    CMSimpleQueueRef queue_snapshot = nullptr;
    CMIODeviceStreamQueueAlteredProc proc = nullptr;
    void* ref = nullptr;
    {
      std::lock_guard lock(mutex);
      queue_snapshot = queue;
      proc = altered_proc;
      ref = altered_ref;
    }
    if (!queue_snapshot) return;
    if (CMSimpleQueueGetFullness(queue_snapshot) >= 1.0) return;
    if (!clock) {
      std::lock_guard lock(mutex);
      if (!clock) {
        CMIOStreamClockCreate(kCFAllocatorDefault,
                              CFSTR("CrossDeskCamera::Stream::clock"), this,
                              CMTimeMake(1, 10), 100, 10, &clock);
      }
    }
    if (!clock) return;
    if (nv12.size() != kNv12Bytes) nv12.resize(kNv12Bytes);
    client.Snapshot(nv12.data());
    CVPixelBufferRef pixel = nullptr;
    if (CVPixelBufferCreate(kCFAllocatorDefault, kWidth, kHeight,
                            kCVPixelFormatType_32BGRA, nullptr, &pixel) !=
            kCVReturnSuccess ||
        !pixel)
      return;
    CVPixelBufferLockBaseAddress(pixel, 0);
    auto* base = static_cast<uint8_t*>(CVPixelBufferGetBaseAddress(pixel));
    const size_t stride = CVPixelBufferGetBytesPerRow(pixel);
    if (base && stride >= size_t(kWidth) * 4)
      Nv12ToBgra(nv12.data(), base, stride);
    CVPixelBufferUnlockBaseAddress(pixel, 0);

    if (first_frame_time == 0) first_frame_time = mach_absolute_time();
    const double scale = kFps * 100.0;
    const CMTime frame_duration = CMTimeMakeWithSeconds(1.0 / kFps, int32_t(scale));
    const CMTime first_time = CMTimeMake(
        int64_t((first_frame_time / double(NSEC_PER_SEC)) * scale),
        int32_t(scale));
    const CMTime presentation_time = CMTimeAdd(
        first_time, CMTimeMultiply(frame_duration,
                                   static_cast<int32_t>(sequence_number)));
    CMSampleTimingInfo timing{};
    timing.duration = frame_duration;
    timing.presentationTimeStamp = presentation_time;
    timing.decodeTimeStamp = presentation_time;
    CMIOStreamClockPostTimingEvent(presentation_time, mach_absolute_time(), true,
                                   clock);

    CMVideoFormatDescriptionRef format = nullptr;
    if (CMVideoFormatDescriptionCreateForImageBuffer(kCFAllocatorDefault, pixel,
                                                     &format) != noErr ||
        !format) {
      CVPixelBufferRelease(pixel);
      return;
    }
    sequence_number = CMIOGetNextSequenceNumber(sequence_number);
    CMSampleBufferRef sample = nullptr;
    const OSStatus status = CMIOSampleBufferCreateForImageBuffer(
        kCFAllocatorDefault, pixel, format, &timing, sequence_number,
        kCMIOSampleBufferNoDiscontinuities, &sample);
    CVPixelBufferRelease(pixel);
    CFRelease(format);
    if (status != noErr || !sample) return;
    const OSStatus enqueue = CMSimpleQueueEnqueue(queue_snapshot, sample);
    if (enqueue == noErr && proc) proc(object_id, sample, ref);
    CFRelease(sample);
  }
};

struct PluginState {
  CMIOObjectID plugin_id = 0;
  CMIOObjectID device_id = 0;
  CMIOObjectID stream_id = 0;
  bool initialized = false;
  StreamState stream;
};

std::mutex g_state_mutex;
PluginState& State() {
  static PluginState* state = new PluginState();
  return *state;
}

void SetStringProperty(void* data, UInt32* data_used, CFStringRef value) {
  *static_cast<CFStringRef*>(data) = value;
  if (data_used) *data_used = sizeof(CFStringRef);
}

void SetUInt32Property(void* data, UInt32* data_used, UInt32 value) {
  *static_cast<UInt32*>(data) = value;
  if (data_used) *data_used = sizeof(UInt32);
}

ObjectKind KindForObject(CMIOObjectID id, PluginState** state_out) {
  PluginState& state = State();
  if (id == state.plugin_id && state.plugin_id != 0) {
    if (state_out) *state_out = &state;
    return ObjectKind::kPlugin;
  }
  if (id == state.device_id && state.device_id != 0) {
    if (state_out) *state_out = &state;
    return ObjectKind::kDevice;
  }
  if (id == state.stream_id && state.stream_id != 0) {
    if (state_out) *state_out = &state;
    return ObjectKind::kStream;
  }
  return ObjectKind::kNone;
}

Boolean ObjectHasProperty(CMIOObjectID id, const CMIOObjectPropertyAddress& address) {
  PluginState* state = nullptr;
  const ObjectKind kind = KindForObject(id, &state);
  switch (kind) {
    case ObjectKind::kPlugin:
      return address.mSelector == kCMIOObjectPropertyName;
    case ObjectKind::kDevice:
      switch (address.mSelector) {
        case kCMIOObjectPropertyName:
        case kCMIOObjectPropertyManufacturer:
        case kCMIOObjectPropertyElementCategoryName:
        case kCMIOObjectPropertyElementNumberName:
        case kCMIODevicePropertyPlugIn:
        case kCMIODevicePropertyDeviceUID:
        case kCMIODevicePropertyModelUID:
        case kCMIODevicePropertyTransportType:
        case kCMIODevicePropertyDeviceIsAlive:
        case kCMIODevicePropertyDeviceHasChanged:
        case kCMIODevicePropertyDeviceIsRunning:
        case kCMIODevicePropertyDeviceIsRunningSomewhere:
        case kCMIODevicePropertyDeviceCanBeDefaultDevice:
        case kCMIODevicePropertyHogMode:
        case kCMIODevicePropertyLatency:
        case kCMIODevicePropertyStreams:
        case kCMIODevicePropertyExcludeNonDALAccess:
        case kCMIODevicePropertyCanProcessAVCCommand:
        case kCMIODevicePropertyCanProcessRS422Command:
        case kCMIODevicePropertyDeviceMaster:
          return true;
        default:
          return false;
      }
    case ObjectKind::kStream:
      switch (address.mSelector) {
        case kCMIOObjectPropertyName:
        case kCMIOObjectPropertyElementName:
        case kCMIOStreamPropertyFormatDescriptions:
        case kCMIOStreamPropertyFormatDescription:
        case kCMIOStreamPropertyFrameRateRanges:
        case kCMIOStreamPropertyFrameRate:
        case kCMIOStreamPropertyFrameRates:
        case kCMIOStreamPropertyMinimumFrameRate:
        case kCMIOStreamPropertyClock:
          return true;
        default:
          return false;
      }
    default:
      return false;
  }
}

UInt32 ObjectPropertyDataSize(CMIOObjectID id, const CMIOObjectPropertyAddress& address) {
  PluginState* state = nullptr;
  const ObjectKind kind = KindForObject(id, &state);
  if (kind == ObjectKind::kPlugin) {
    return address.mSelector == kCMIOObjectPropertyName ? sizeof(CFStringRef) : 0;
  }
  if (kind == ObjectKind::kDevice) {
    switch (address.mSelector) {
      case kCMIOObjectPropertyName:
      case kCMIOObjectPropertyManufacturer:
      case kCMIOObjectPropertyElementCategoryName:
      case kCMIOObjectPropertyElementNumberName:
      case kCMIODevicePropertyDeviceUID:
      case kCMIODevicePropertyModelUID:
        return sizeof(CFStringRef);
      case kCMIODevicePropertyPlugIn:
      case kCMIODevicePropertyLatency:
        return sizeof(CMIOObjectID);
      case kCMIODevicePropertyTransportType:
      case kCMIODevicePropertyDeviceIsAlive:
      case kCMIODevicePropertyDeviceHasChanged:
      case kCMIODevicePropertyDeviceIsRunning:
      case kCMIODevicePropertyDeviceIsRunningSomewhere:
      case kCMIODevicePropertyDeviceCanBeDefaultDevice:
      case kCMIODevicePropertyExcludeNonDALAccess:
        return sizeof(UInt32);
      case kCMIODevicePropertyHogMode:
      case kCMIODevicePropertyDeviceMaster:
        return sizeof(pid_t);
      case kCMIODevicePropertyStreams:
        return sizeof(CMIOStreamID);
      case kCMIODevicePropertyCanProcessAVCCommand:
      case kCMIODevicePropertyCanProcessRS422Command:
        return sizeof(Boolean);
      default:
        return 0;
    }
  }
  if (kind == ObjectKind::kStream) {
    switch (address.mSelector) {
      case kCMIOObjectPropertyName:
      case kCMIOObjectPropertyElementName:
      case kCMIOStreamPropertyFormatDescriptions:
      case kCMIOStreamPropertyFormatDescription:
        return sizeof(CFTypeRef);
      case kCMIOStreamPropertyFrameRateRanges:
        return sizeof(AudioValueRange);
      case kCMIOStreamPropertyFrameRate:
      case kCMIOStreamPropertyFrameRates:
      case kCMIOStreamPropertyMinimumFrameRate:
        return sizeof(Float64);
      case kCMIOStreamPropertyClock:
        return sizeof(CFTypeRef);
      default:
        return 0;
    }
  }
  return 0;
}

void ObjectGetPropertyData(CMIOObjectID id,
                           const CMIOObjectPropertyAddress& address,
                           UInt32 data_size, UInt32* data_used, void* data) {
  if (data_size == 0 || !data) return;
  PluginState* state = nullptr;
  const ObjectKind kind = KindForObject(id, &state);
  if (!state) return;
  if (data_used) *data_used = 0;
  if (kind == ObjectKind::kPlugin) {
    if (address.mSelector == kCMIOObjectPropertyName)
      SetStringProperty(data, data_used, CFSTR("CrossDesk Camera Plugin"));
    return;
  }
  if (kind == ObjectKind::kDevice) {
    switch (address.mSelector) {
      case kCMIOObjectPropertyName:
        SetStringProperty(data, data_used, CFSTR("CrossDesk Camera"));
        break;
      case kCMIOObjectPropertyManufacturer:
        SetStringProperty(data, data_used, CFSTR("CrossDesk"));
        break;
      case kCMIOObjectPropertyElementCategoryName:
        SetStringProperty(data, data_used, CFSTR("CrossDesk Camera"));
        break;
      case kCMIOObjectPropertyElementNumberName:
        SetStringProperty(data, data_used, CFSTR("CrossDesk Camera"));
        break;
      case kCMIODevicePropertyPlugIn:
        *static_cast<CMIOObjectID*>(data) = state->plugin_id;
        if (data_used) *data_used = sizeof(CMIOObjectID);
        break;
      case kCMIODevicePropertyDeviceUID:
        SetStringProperty(data, data_used, CFSTR("CrossDeskCamera"));
        break;
      case kCMIODevicePropertyModelUID:
        SetStringProperty(data, data_used, CFSTR("CrossDeskCameraModel"));
        break;
      case kCMIODevicePropertyTransportType:
        SetUInt32Property(data, data_used, kIOAudioDeviceTransportTypeBuiltIn);
        break;
      case kCMIODevicePropertyDeviceIsAlive:
      case kCMIODevicePropertyDeviceIsRunning:
      case kCMIODevicePropertyDeviceIsRunningSomewhere:
      case kCMIODevicePropertyDeviceCanBeDefaultDevice:
        SetUInt32Property(data, data_used, 1);
        break;
      case kCMIODevicePropertyDeviceHasChanged:
      case kCMIODevicePropertyExcludeNonDALAccess:
        SetUInt32Property(data, data_used, 0);
        break;
      case kCMIODevicePropertyHogMode:
        *static_cast<pid_t*>(data) = -1;
        if (data_used) *data_used = sizeof(pid_t);
        break;
      case kCMIODevicePropertyLatency:
        *static_cast<UInt32*>(data) = 0;
        if (data_used) *data_used = sizeof(UInt32);
        break;
      case kCMIODevicePropertyStreams:
        *static_cast<CMIOStreamID*>(data) = state->stream_id;
        if (data_used) *data_used = sizeof(CMIOStreamID);
        break;
      case kCMIODevicePropertyCanProcessAVCCommand:
      case kCMIODevicePropertyCanProcessRS422Command:
        *static_cast<Boolean*>(data) = false;
        if (data_used) *data_used = sizeof(Boolean);
        break;
      case kCMIODevicePropertyDeviceMaster:
        *static_cast<pid_t*>(data) = 0;
        if (data_used) *data_used = sizeof(pid_t);
        break;
      default:
        break;
    }
    return;
  }
  if (kind == ObjectKind::kStream) {
    StreamState& stream = state->stream;
    switch (address.mSelector) {
      case kCMIOObjectPropertyName:
        SetStringProperty(data, data_used, CFSTR("CrossDesk Camera Stream"));
        break;
      case kCMIOObjectPropertyElementName:
        SetStringProperty(data, data_used, CFSTR("CrossDesk Camera Stream"));
        break;
      case kCMIOStreamPropertyFormatDescription: {
        CMVideoFormatDescriptionRef format = stream.GetFormatRetained();
        if (format) {
          *static_cast<CMVideoFormatDescriptionRef*>(data) = format;
          if (data_used) *data_used = sizeof(CMFormatDescriptionRef);
        }
        break;
      }
      case kCMIOStreamPropertyFormatDescriptions: {
        CMVideoFormatDescriptionRef format = stream.GetFormatRetained();
        if (format) {
          CFArrayRef array = CFArrayCreate(kCFAllocatorDefault,
                                           reinterpret_cast<const void**>(&format),
                                           1, &kCFTypeArrayCallBacks);
          CFRelease(format);
          if (array) {
            *static_cast<CFArrayRef*>(data) = array;
            if (data_used) *data_used = sizeof(CFArrayRef);
          }
        }
        break;
      }
      case kCMIOStreamPropertyFrameRateRanges: {
        AudioValueRange range{};
        range.mMinimum = kFps;
        range.mMaximum = kFps;
        *static_cast<AudioValueRange*>(data) = range;
        if (data_used) *data_used = sizeof(AudioValueRange);
        break;
      }
      case kCMIOStreamPropertyFrameRate:
      case kCMIOStreamPropertyFrameRates:
      case kCMIOStreamPropertyMinimumFrameRate:
        *static_cast<Float64*>(data) = kFps;
        if (data_used) *data_used = sizeof(Float64);
        break;
      case kCMIOStreamPropertyClock: {
        CFTypeRef clock = nullptr;
        {
          std::lock_guard lock(stream.mutex);
          if (!stream.clock) {
            CMIOStreamClockCreate(kCFAllocatorDefault,
                                  CFSTR("CrossDeskCamera::Stream::clock"),
                                  &stream, CMTimeMake(1, 10), 100, 10,
                                  &stream.clock);
          }
          clock = stream.clock;
          if (clock) CFRetain(clock);
        }
        if (clock) {
          *static_cast<CFTypeRef*>(data) = clock;
          if (data_used) *data_used = sizeof(CFTypeRef);
        }
        break;
      }
      default:
        break;
    }
  }
}

Boolean IsPropertySettable(CMIOObjectID id, const CMIOObjectPropertyAddress& address) {
  (void)id;
  (void)address;
  return false;
}

OSStatus SetPropertyData(CMIOObjectID, const CMIOObjectPropertyAddress&,
                         UInt32, const void*, UInt32, const void*) {
  return kCMIOHardwareNoError;
}

// ---- CMIOHardwarePlugInInterface implementation ----

static UInt32 g_ref_count = 0;
PluginState* g_interface_state = nullptr;

HRESULT HardwarePlugIn_QueryInterface(CMIOHardwarePlugInRef self,
                                      REFIID uuid, LPVOID* interface) {
  if (!interface) return E_POINTER;
  *interface = nullptr;
  CFUUIDRef cf_uuid = CFUUIDCreateFromUUIDBytes(kCFAllocatorDefault, uuid);
  CFStringRef uuid_string = CFUUIDCreateString(kCFAllocatorDefault, cf_uuid);
  CFStringRef plugin_uuid =
      CFUUIDCreateString(kCFAllocatorDefault, kCMIOHardwarePlugInInterfaceID);
  const bool match = uuid_string && plugin_uuid &&
                     CFEqual(uuid_string, plugin_uuid);
  if (uuid_string) CFRelease(uuid_string);
  if (plugin_uuid) CFRelease(plugin_uuid);
  if (cf_uuid) CFRelease(cf_uuid);
  if (!match) return E_NOINTERFACE;
  g_ref_count += 1;
  // Return the vtable pointer interface expected by CoreMediaIO.
  *interface = static_cast<void*>(CrossDeskPlugInRef());
  return kCMIOHardwareNoError;
}

ULONG HardwarePlugIn_AddRef(CMIOHardwarePlugInRef) { return ++g_ref_count; }
ULONG HardwarePlugIn_Release(CMIOHardwarePlugInRef) {
  return g_ref_count > 0 ? --g_ref_count : 0;
}

OSStatus HardwarePlugIn_Initialize(CMIOHardwarePlugInRef) {
  return kCMIOHardwareUnspecifiedError;
}

OSStatus HardwarePlugIn_InitializeWithObjectID(CMIOHardwarePlugInRef,
                                               CMIOObjectID object_id) {
  std::lock_guard lock(g_state_mutex);
  PluginState& state = State();
  if (state.initialized) return kCMIOHardwareNoError;
  state.plugin_id = object_id;
  OSStatus error = CMIOObjectCreate(CrossDeskPlugInRef(), kCMIOObjectSystemObject,
                                    kCMIODeviceClassID, &state.device_id);
  if (error != noErr) return error;
  error = CMIOObjectCreate(CrossDeskPlugInRef(), state.device_id,
                           kCMIOStreamClassID, &state.stream_id);
  if (error != noErr) return error;
  state.stream.object_id = state.stream_id;
  state.stream.device_id = state.device_id;
  error = CMIOObjectsPublishedAndDied(CrossDeskPlugInRef(),
                                      kCMIOObjectSystemObject, 1,
                                      &state.device_id, 0, nullptr);
  if (error != kCMIOHardwareNoError) return error;
  error = CMIOObjectsPublishedAndDied(CrossDeskPlugInRef(), state.device_id, 1,
                                      &state.stream_id, 0, nullptr);
  if (error != kCMIOHardwareNoError) return error;
  state.initialized = true;
  return kCMIOHardwareNoError;
}

OSStatus HardwarePlugIn_Teardown(CMIOHardwarePlugInRef) {
  std::lock_guard lock(g_state_mutex);
  PluginState& state = State();
  if (!state.initialized) return kCMIOHardwareNoError;
  state.stream.Stop();
  return kCMIOHardwareNoError;
}

void HardwarePlugIn_ObjectShow(CMIOHardwarePlugInRef, CMIOObjectID) {}

Boolean HardwarePlugIn_ObjectHasProperty(
    CMIOHardwarePlugInRef, CMIOObjectID object_id,
    const CMIOObjectPropertyAddress* address) {
  if (!address) return false;
  return ObjectHasProperty(object_id, *address);
}

OSStatus HardwarePlugIn_ObjectIsPropertySettable(
    CMIOHardwarePlugInRef, CMIOObjectID object_id,
    const CMIOObjectPropertyAddress* address, Boolean* is_settable) {
  if (!address || !is_settable) return kCMIOHardwareBadObjectError;
  *is_settable = IsPropertySettable(object_id, *address);
  return kCMIOHardwareNoError;
}

OSStatus HardwarePlugIn_ObjectGetPropertyDataSize(
    CMIOHardwarePlugInRef, CMIOObjectID object_id,
    const CMIOObjectPropertyAddress* address, UInt32, const void*,
    UInt32* data_size) {
  if (!address || !data_size) return kCMIOHardwareBadObjectError;
  if (KindForObject(object_id, nullptr) == ObjectKind::kNone)
    return kCMIOHardwareBadObjectError;
  *data_size = ObjectPropertyDataSize(object_id, *address);
  return kCMIOHardwareNoError;
}

OSStatus HardwarePlugIn_ObjectGetPropertyData(
    CMIOHardwarePlugInRef, CMIOObjectID object_id,
    const CMIOObjectPropertyAddress* address, UInt32, const void*, UInt32 data_size,
    UInt32* data_used, void* data) {
  if (!address || !data_used || !data) return kCMIOHardwareBadObjectError;
  ObjectGetPropertyData(object_id, *address, data_size, data_used, data);
  return kCMIOHardwareNoError;
}

OSStatus HardwarePlugIn_ObjectSetPropertyData(
    CMIOHardwarePlugInRef, CMIOObjectID object_id,
    const CMIOObjectPropertyAddress* address, UInt32 qualifier_size,
    const void* qualifier, UInt32 data_size, const void* data) {
  if (!address) return kCMIOHardwareBadObjectError;
  return SetPropertyData(object_id, *address, qualifier_size, qualifier,
                         data_size, data);
}

OSStatus HardwarePlugIn_StreamCopyBufferQueue(
    CMIOHardwarePlugInRef, CMIOStreamID stream_id,
    CMIODeviceStreamQueueAlteredProc proc, void* ref, CMSimpleQueueRef* queue) {
  if (!queue) return kCMIOHardwareBadObjectError;
  PluginState& state = State();
  if (stream_id != state.stream_id) return kCMIOHardwareBadObjectError;
  *queue = state.stream.CopyQueue(proc, ref);
  return *queue ? kCMIOHardwareNoError : kCMIOHardwareUnspecifiedError;
}

OSStatus HardwarePlugIn_DeviceStartStream(CMIOHardwarePlugInRef,
                                         CMIODeviceID device_id,
                                         CMIOStreamID stream_id) {
  PluginState& state = State();
  if (device_id != state.device_id || stream_id != state.stream_id)
    return kCMIOHardwareBadObjectError;
  state.stream.StartServing();
  return kCMIOHardwareNoError;
}

OSStatus HardwarePlugIn_DeviceStopStream(CMIOHardwarePlugInRef,
                                        CMIODeviceID device_id,
                                        CMIOStreamID stream_id) {
  PluginState& state = State();
  if (device_id != state.device_id || stream_id != state.stream_id)
    return kCMIOHardwareBadObjectError;
  state.stream.StopServing();
  return kCMIOHardwareNoError;
}

OSStatus HardwarePlugIn_DeviceSuspend(CMIOHardwarePlugInRef, CMIODeviceID) {
  return kCMIOHardwareNoError;
}
OSStatus HardwarePlugIn_DeviceResume(CMIOHardwarePlugInRef, CMIODeviceID) {
  return kCMIOHardwareNoError;
}
OSStatus HardwarePlugIn_DeviceProcessAVCCommand(CMIOHardwarePlugInRef,
                                               CMIODeviceID,
                                               CMIODeviceAVCCommand*) {
  return kCMIOHardwareNoError;
}
OSStatus HardwarePlugIn_DeviceProcessRS422Command(CMIOHardwarePlugInRef,
                                                 CMIODeviceID,
                                                 CMIODeviceRS422Command*) {
  return kCMIOHardwareNoError;
}
OSStatus HardwarePlugIn_StreamDeckPlay(CMIOHardwarePlugInRef, CMIOStreamID) {
  return kCMIOHardwareIllegalOperationError;
}
OSStatus HardwarePlugIn_StreamDeckStop(CMIOHardwarePlugInRef, CMIOStreamID) {
  return kCMIOHardwareIllegalOperationError;
}
OSStatus HardwarePlugIn_StreamDeckJog(CMIOHardwarePlugInRef, CMIOStreamID,
                                      SInt32) {
  return kCMIOHardwareIllegalOperationError;
}
OSStatus HardwarePlugIn_StreamDeckCueTo(CMIOHardwarePlugInRef, CMIOStreamID,
                                        Float64, Boolean) {
  return kCMIOHardwareIllegalOperationError;
}

CMIOHardwarePlugInInterface g_interface = {
    nullptr,
    reinterpret_cast<HRESULT (*)(void*, CFUUIDBytes, void**)>(HardwarePlugIn_QueryInterface),
    reinterpret_cast<ULONG (*)(void*)>(HardwarePlugIn_AddRef),
    reinterpret_cast<ULONG (*)(void*)>(HardwarePlugIn_Release),
    HardwarePlugIn_Initialize,
    HardwarePlugIn_InitializeWithObjectID,
    HardwarePlugIn_Teardown,
    HardwarePlugIn_ObjectShow,
    HardwarePlugIn_ObjectHasProperty,
    HardwarePlugIn_ObjectIsPropertySettable,
    HardwarePlugIn_ObjectGetPropertyDataSize,
    HardwarePlugIn_ObjectGetPropertyData,
    HardwarePlugIn_ObjectSetPropertyData,
    HardwarePlugIn_DeviceSuspend,
    HardwarePlugIn_DeviceResume,
    HardwarePlugIn_DeviceStartStream,
    HardwarePlugIn_DeviceStopStream,
    HardwarePlugIn_DeviceProcessAVCCommand,
    HardwarePlugIn_DeviceProcessRS422Command,
    HardwarePlugIn_StreamCopyBufferQueue,
    HardwarePlugIn_StreamDeckPlay,
    HardwarePlugIn_StreamDeckStop,
    HardwarePlugIn_StreamDeckJog,
    HardwarePlugIn_StreamDeckCueTo};

CMIOHardwarePlugInInterface* g_interface_ptr = &g_interface;
CMIOHardwarePlugInRef g_plugin_ref = &g_interface_ptr;

}  // namespace

extern "C" __attribute__((visibility("default"))) CMIOHardwarePlugInRef
CrossDeskPlugInRef() {
  return g_plugin_ref;
}

extern "C" __attribute__((visibility("default"))) void* PlugInMain(
    CFAllocatorRef, CFUUIDRef requested_type_uuid) {
  if (!requested_type_uuid ||
      !CFEqual(requested_type_uuid, kCMIOHardwarePlugInTypeID))
    return nullptr;
  return CrossDeskPlugInRef();
}