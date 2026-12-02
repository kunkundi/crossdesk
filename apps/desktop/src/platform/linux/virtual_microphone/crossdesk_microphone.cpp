#include "features/devices/virtual_microphone.h"

#include <pulse/pulseaudio.h>

#include <chrono>
#include <string>
#include <thread>

#include "rd_log.h"

namespace crossdesk {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr pa_sample_spec kPcm{PA_SAMPLE_S16NE, 48000, 1};
constexpr uint32_t kFrameBytes = 480 * sizeof(int16_t);  // 10 ms
constexpr uint32_t kMaxPacketBytes = 12 * kFrameBytes;   // Opus limit
constexpr uint32_t kTargetBytes = 24 * kFrameBytes;

struct Device {
  const char* name;
  const char* module;
  const char* arguments;
  uint32_t index = PA_INVALID_INDEX;
  uint32_t owned_module = PA_INVALID_INDEX;
};

struct Endpoint {
  uint32_t index = PA_INVALID_INDEX;
  uint32_t module = PA_INVALID_INDEX;
  bool found_or_absent = false;
};

template <typename Info>
void GotEndpoint(pa_context* context, const Info* info, int eol, void* data) {
  auto& endpoint = *static_cast<Endpoint*>(data);
  if (info) {
    endpoint.index = info->index;
    endpoint.module = info->owner_module;
  }
  endpoint.found_or_absent = eol > 0 ||
      (eol < 0 && pa_context_errno(context) == PA_ERR_NOENTITY);
}

void GotModule(pa_context*, uint32_t index, void* data) {
  *static_cast<uint32_t*>(data) = index;
}
}  // namespace

// All PulseAudio calls, including mainloop dispatch, are serialized by the
// VirtualMicrophone mutex. The media callback only ever iterates without waiting.
struct VirtualMicrophone::PulseCable {
  pa_mainloop* loop = pa_mainloop_new();
  pa_context* context = nullptr;
  pa_stream* stream = nullptr;
  Device sink{"crossdesk_mic_feed", "module-null-sink",
              "sink_name=crossdesk_mic_feed rate=48000 channels=1 channel_map=mono "
              "sink_properties='device.description=CrossDesk-Microphone-Feed "
              "device.class=abstract priority.session=-1'"};
  Device source{"crossdesk_microphone", "module-remap-source",
                "master=crossdesk_mic_feed.monitor source_name=crossdesk_microphone "
                "source_properties='device.description=CrossDesk-Microphone priority.session=-1' "
                "channels=1 channel_map=mono"};
  Clock::time_point deadline = Clock::now() + 2s;

  template <typename Predicate>
  bool WaitFor(Predicate ready) {
    while (!ready()) {
      if (Clock::now() >= deadline || !PA_CONTEXT_IS_GOOD(pa_context_get_state(context)) ||
          pa_mainloop_iterate(loop, 0, nullptr) < 0) return false;
      if (!ready()) std::this_thread::sleep_for(1ms);
    }
    return true;
  }

  bool Finish(pa_operation* op) {
    if (!op) return false;
    const bool done = WaitFor([&] { return pa_operation_get_state(op) != PA_OPERATION_RUNNING; }) &&
                      pa_operation_get_state(op) == PA_OPERATION_DONE;
    if (!done) pa_operation_cancel(op);
    pa_operation_unref(op);
    return done;
  }

  template <typename Lookup>
  bool EnsureDevice(Device& device, Lookup lookup) {
    const auto find = [&]() {
      Endpoint result;
      if (!Finish(lookup(context, device.name, GotEndpoint, &result))) return Endpoint{};
      return result;
    };

    auto endpoint = find();
    if (!endpoint.found_or_absent) return false;
    if (endpoint.index == PA_INVALID_INDEX) {
      if (!Finish(pa_context_load_module(context, device.module, device.arguments,
                                         GotModule, &device.owned_module)) ||
          device.owned_module == PA_INVALID_INDEX) return false;
      // The session manager may publish the node after acknowledging the load.
      do {
        endpoint = find();
      } while (endpoint.found_or_absent && endpoint.index == PA_INVALID_INDEX &&
               Clock::now() < deadline);
      if (endpoint.module != device.owned_module) return false;
    } else {
      // PipeWire can mark a virtual sink as PA_SINK_HARDWARE. Verify its
      // owning module before sending any speech to an existing device.
      struct ExistingModule {
        std::string name;
        std::string master;
      } module;
      if (endpoint.module == PA_INVALID_INDEX) return false;
      auto* op = pa_context_get_module_info(context, endpoint.module,
          [](pa_context*, const pa_module_info* info, int, void* data) {
            if (!info || !info->name) return;
            auto& module = *static_cast<ExistingModule*>(data);
            module.name = info->name;
            if (module.name == "module-remap-source" && info->argument) {
              if (auto* args = pa_proplist_from_string(info->argument)) {
                if (const char* master = pa_proplist_gets(args, "master")) module.master = master;
                pa_proplist_free(args);
              }
            }
          }, &module);
      if (!Finish(op) || module.name != device.module ||
          (&device == &source && module.master != "crossdesk_mic_feed.monitor")) {
        LOG_WARN("Existing {} has an incompatible microphone route", device.name);
        return false;
      }
    }
    device.index = endpoint.index;
    return true;
  }

  bool Open() {
    if (!loop) return false;
    context = pa_context_new(pa_mainloop_get_api(loop), "CrossDesk microphone");
    if (!context || pa_context_connect(context, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) < 0 ||
        !WaitFor([&] { return pa_context_get_state(context) == PA_CONTEXT_READY; })) return false;

    pa_context_set_subscribe_callback(context, [](pa_context*, pa_subscription_event_type_t type,
                                                  uint32_t index, void* data) {
      auto& self = *static_cast<PulseCable*>(data);
      if ((type & PA_SUBSCRIPTION_EVENT_FACILITY_MASK) == PA_SUBSCRIPTION_EVENT_SOURCE &&
          (type & PA_SUBSCRIPTION_EVENT_TYPE_MASK) == PA_SUBSCRIPTION_EVENT_REMOVE &&
          self.source.index == index) self.source.index = PA_INVALID_INDEX;
    }, this);
    if (!Finish(pa_context_subscribe(context, PA_SUBSCRIPTION_MASK_SOURCE, nullptr, nullptr)) ||
        !EnsureDevice(sink, pa_context_get_sink_info_by_name) ||
        !EnsureDevice(source, pa_context_get_source_info_by_name)) return false;

    stream = pa_stream_new(context, "Forwarded microphone", &kPcm, nullptr);
    constexpr auto flags = static_cast<pa_stream_flags_t>(
        PA_STREAM_DONT_MOVE | PA_STREAM_ADJUST_LATENCY);
    const pa_buffer_attr buffer{kTargetBytes + kMaxPacketBytes, kTargetBytes, 3 * kFrameBytes,
                                kFrameBytes, uint32_t(-1)};
    return stream && pa_stream_connect_playback(stream, sink.name, &buffer, flags, nullptr, nullptr) == 0 &&
           WaitFor([&] {
             const auto state = pa_stream_get_state(stream);
             return state == PA_STREAM_READY || !PA_STREAM_IS_GOOD(state);
           }) && pa_stream_get_state(stream) == PA_STREAM_READY &&
           pa_stream_get_device_index(stream) == sink.index;
  }

  // One iteration can handle only part of a PulseAudio request. Service
  // pending reads and writes without blocking the RTC media callback.
  bool Dispatch() {
    for (int i = 0; i < 32; ++i) {
      const int events = pa_mainloop_iterate(loop, 0, nullptr);
      if (events <= 0) return events == 0;
    }
    return true;
  }

  bool Push(const void* pcm, size_t bytes) {
    if (!Dispatch() || source.index == PA_INVALID_INDEX ||
        pa_context_get_state(context) != PA_CONTEXT_READY ||
        pa_stream_get_state(stream) != PA_STREAM_READY ||
        pa_stream_get_device_index(stream) != sink.index) return false;

    const auto writable = pa_stream_writable_size(stream);
    if (writable == size_t(-1)) return false;
    // writable is the server's outstanding request. An intact Opus packet
    // may exceed it. There is room for one such packet above the target.
    if (!writable) return true;
    return pa_stream_write(stream, pcm, bytes, nullptr, 0, PA_SEEK_RELATIVE) == 0 &&
           Dispatch();
  }

  ~PulseCable() {
    if (stream) {
      pa_stream_disconnect(stream);
      pa_stream_unref(stream);
    }
    if (context) {
      deadline = Clock::now() + 500ms;
      for (const auto module : {source.owned_module, sink.owned_module}) {
        if (module != PA_INVALID_INDEX && pa_context_get_state(context) == PA_CONTEXT_READY)
          Finish(pa_context_unload_module(context, module, nullptr, nullptr));
      }
      pa_context_disconnect(context);
      pa_context_unref(context);
    }
    if (loop) pa_mainloop_free(loop);
  }
};

VirtualMicrophone::VirtualMicrophone() = default;
VirtualMicrophone::~VirtualMicrophone() = default;

bool VirtualMicrophone::Open() {
  std::lock_guard lock(mutex_);
  if (cable_) return true;
  auto cable = std::make_unique<PulseCable>();
  if (!cable->Open()) {
    LOG_WARN("Cannot open the Linux virtual microphone: {}",
             cable->context ? pa_strerror(pa_context_errno(cable->context)) : "no audio context");
    return false;
  }
  cable_ = std::move(cable);
  return true;
}

bool VirtualMicrophone::Push(const void* pcm, std::size_t bytes) {
  if (!pcm || !bytes || bytes % sizeof(std::int16_t) || bytes > kMaxPacketBytes) return false;
  std::lock_guard lock(mutex_);
  return cable_ && cable_->Push(pcm, bytes);
}

// SDL device IDs belong to the controller capture and ordinary playback paths.
// PulseCable monitors the host endpoints on its own PulseAudio connection.
bool VirtualMicrophone::DeviceRemoved(std::uint32_t) { return false; }

void VirtualMicrophone::Close() {
  std::lock_guard lock(mutex_);
  cable_.reset();
}

}  // namespace crossdesk
