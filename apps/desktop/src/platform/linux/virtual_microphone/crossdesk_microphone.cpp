#include "features/devices/virtual_microphone.h"

#include <pulse/pulseaudio.h>

#include <chrono>
#include <string>
#include <thread>
#include <utility>

#include "rd_log.h"

namespace crossdesk {
namespace {
using Clock = std::chrono::steady_clock;
using Status = MicrophoneInputStatus;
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

  // Only the GUI tick initiates changes. Dispatch may deliver replies on
  // either thread, so callbacks just record results under the cable lock.
  enum class Operation { read, select, restore };
  pa_operation* pending = nullptr;
  Operation operation = Operation::read;
  Operation verifying = Operation::read;
  Clock::time_point confirm_by{};
  bool success = false;
  bool dirty = false;
  int stale_reads = 0;
  bool disconnected = false;
  std::string current, previous, before_open;
  uint64_t requested = 0;
  bool select_once = false;

  static void ReadDefault(pa_context*, const pa_server_info* info, void* data) {
    auto& self = *static_cast<PulseCable*>(data);
    self.success = info != nullptr;
    self.current = info && info->default_source_name ? info->default_source_name : "";
  }

  Status Failed() {
    LOG_WARN("Cannot update the default microphone: {}", pa_strerror(pa_context_errno(context)));
    select_once = false;
    verifying = Operation::read;
    dirty = false;
    return Status::failed;
  }

  Status Start(Operation next) {
    operation = next;
    success = false;
    deadline = Clock::now() + 500ms;
    if (next == Operation::read) {
      dirty = false;
      pending = pa_context_get_server_info(context, ReadDefault, this);
    } else {
      pending = pa_context_set_default_source(
          context, next == Operation::select ? source.name : previous.c_str(),
          [](pa_context*, int ok, void* data) {
            static_cast<PulseCable*>(data)->success = ok != 0;
          }, this);
    }
    return pending ? Status::pending : Failed();
  }

  Status Update(uint64_t generation) {
    if (!Dispatch() || pa_context_get_state(context) != PA_CONTEXT_READY ||
        source.index == PA_INVALID_INDEX || pa_stream_get_state(stream) != PA_STREAM_READY) {
      disconnected = true;
      return Status::disconnected;
    }
    if (generation != requested) {
      requested = generation;
      select_once = generation != 0;
      dirty = true;
    }
    if (!pending) {
      stale_reads = 0;
      if (dirty && (select_once || !previous.empty())) return Start(Operation::read);
      return Status::ready;
    }
    const auto state = pa_operation_get_state(pending);
    if (state == PA_OPERATION_RUNNING) {
      if (Clock::now() < deadline) return Status::pending;
      pa_operation_cancel(pending);
    }
    pa_operation_unref(std::exchange(pending, nullptr));
    if (state != PA_OPERATION_DONE || !success) {
      if (operation == Operation::restore) previous.clear();
      return Failed();
    }
    // Re-read after a write or a concurrent server change. A stop received
    // during selection must still restore once the selection takes effect.
    if (operation != Operation::read) {
      verifying = operation;
      confirm_by = Clock::now() + 500ms;
      return Start(Operation::read);
    }
    // PipeWire's policy manager may publish the new default after the
    // operation reply. Only retry the read, never force a second write.
    if ((verifying == Operation::select && current == previous) ||
        (verifying == Operation::restore && current == source.name)) {
      if (Clock::now() < confirm_by) return Start(Operation::read);
      previous.clear();
      return Failed();
    }
    verifying = Operation::read;
    // A media callback may have dispatched the read reply and then a user
    // change before this tick. Never restore from that stale reply. Bound
    // retries so a stream of server events cannot hold up shutdown.
    if (dirty && (select_once || !previous.empty())) {
      if (++stale_reads > 3) return Failed();
      return Start(Operation::read);
    }
    if (current != source.name) previous.clear();
    if (!generation) {
      if (!previous.empty()) return Start(Operation::restore);
      return Status::ready;
    }
    if (!std::exchange(select_once, false)) return Status::ready;
    // Creating a node can itself change the default. Remember the baseline
    // before loading modules and respect a different device chosen since.
    auto baseline = std::exchange(before_open, {});
    if (current == source.name) {
      if (previous.empty() && source.owned_module != PA_INVALID_INDEX && baseline != source.name)
        previous = std::move(baseline);
      return Status::ready;
    }
    if (!baseline.empty() && baseline != current) return Status::ready;
    if (current.empty() || current == "crossdesk_mic_feed.monitor") return Failed();
    previous = current;
    return Start(Operation::select);
  }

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

    if (Finish(pa_context_get_server_info(context, ReadDefault, this)) && success)
      before_open = current;
    pa_context_set_subscribe_callback(context, [](pa_context*, pa_subscription_event_type_t type,
                                                  uint32_t index, void* data) {
      auto& self = *static_cast<PulseCable*>(data);
      if ((type & PA_SUBSCRIPTION_EVENT_FACILITY_MASK) == PA_SUBSCRIPTION_EVENT_SERVER)
        self.dirty = true;
      if ((type & PA_SUBSCRIPTION_EVENT_FACILITY_MASK) == PA_SUBSCRIPTION_EVENT_SOURCE &&
          (type & PA_SUBSCRIPTION_EVENT_TYPE_MASK) == PA_SUBSCRIPTION_EVENT_REMOVE &&
          self.source.index == index) self.source.index = PA_INVALID_INDEX;
    }, this);
    constexpr auto events = static_cast<pa_subscription_mask_t>(
        PA_SUBSCRIPTION_MASK_SOURCE | PA_SUBSCRIPTION_MASK_SERVER);
    if (!Finish(pa_context_subscribe(context, events, nullptr, nullptr)) ||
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

  bool Push(const void* pcm, size_t bytes, bool& written) {
    if (!Dispatch() || source.index == PA_INVALID_INDEX ||
        pa_context_get_state(context) != PA_CONTEXT_READY ||
        pa_stream_get_state(stream) != PA_STREAM_READY ||
        pa_stream_get_device_index(stream) != sink.index) return false;

    const auto writable = pa_stream_writable_size(stream);
    if (writable == size_t(-1)) return false;
    // writable is the server's outstanding request. An intact Opus packet
    // may exceed it. There is room for one such packet above the target.
    if (!writable) return true;
    written = pa_stream_write(stream, pcm, bytes, nullptr, 0, PA_SEEK_RELATIVE) == 0 &&
              Dispatch();
    return written;
  }

  ~PulseCable() {
    // Finish before unloading the source, while its identity is still valid.
    if (stream && (pending || !previous.empty())) {
      const auto stop = Clock::now() + 1s;
      dirty = true;
      while (Clock::now() < stop && Update(0) == Status::pending)
        std::this_thread::sleep_for(1ms);
    }
    if (pending) {
      pa_operation_cancel(pending);
      pa_operation_unref(pending);
    }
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

bool VirtualMicrophone::Open(std::uint32_t request) {
  std::lock_guard lock(mutex_);
  BeginRequestLocked(request);
  if (cable_) return true;
  // Do not reuse a node that the previous connection is about to unload.
  if (cleanup_.valid()) cleanup_.get();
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
  bool written = false;
  if (!cable_ || !cable_->Push(pcm, bytes, written)) return false;
  if (written && !receiving_.load()) receiving_ = generation_;
  return true;
}

MicrophoneInputStatus VirtualMicrophone::UpdateDefaultInput(bool enabled) {
  std::unique_lock lock(mutex_, std::try_to_lock);
  if (!lock) return Status::pending;
  if (cleanup_.valid()) {
    if (cleanup_.wait_for(0ms) != std::future_status::ready) return Status::pending;
    cleanup_.get();
  }
  return cable_ ? cable_->Update(enabled ? ReceivingGeneration() : 0) : Status::ready;
}

// SDL device IDs belong to the controller capture and ordinary playback paths.
// Only a failed PulseAudio tick can report the current cable as disconnected.
bool VirtualMicrophone::DeviceRemoved(std::uint32_t device) {
  if (device) return false;
  std::lock_guard lock(mutex_);
  if (!cable_ || !cable_->disconnected) return false;
  CloseLocked();
  return true;
}

void VirtualMicrophone::CloseLocked() {
  request_ = 0;
  receiving_ = 0;
  if (cable_)
    cleanup_ = std::async(std::launch::async, [cable = std::move(cable_)]() mutable {
      cable.reset();
    });
}

void VirtualMicrophone::Close() {
  std::lock_guard lock(mutex_);
  CloseLocked();
}

}  // namespace crossdesk
