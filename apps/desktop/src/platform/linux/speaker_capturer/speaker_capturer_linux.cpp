#include "speaker_capturer_linux.h"

#include <pulse/error.h>
#include <pulse/introspect.h>

#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>

#include "rd_log.h"

namespace crossdesk {
namespace {
constexpr auto kStartupTimeout = std::chrono::seconds(2);
constexpr auto kPollInterval = std::chrono::milliseconds(5);

void ReleaseOperation(pa_operation* operation) {
  if (!operation) return;
  if (pa_operation_get_state(operation) == PA_OPERATION_RUNNING)
    pa_operation_cancel(operation);
  pa_operation_unref(operation);
}
}  // namespace

SpeakerCapturerLinux::~SpeakerCapturerLinux() { Destroy(); }

int SpeakerCapturerLinux::Init(speaker_data_cb cb) {
  if (inited_) return 0;
  cb_ = std::move(cb);
  inited_ = true;
  return 0;
}

// Use nonblocking iterations instead of pa_threaded_mainloop_wait(): a server
// that never replies, disappears, or never reaches STREAM_READY must not leave
// startup/Stop waiting for a signal that will never be delivered.
bool SpeakerCapturerLinux::PumpUntil(
    const std::function<bool()>& ready,
    std::chrono::steady_clock::time_point deadline) {
  while (!stop_flag_) {
    if (ready()) return true;
    if (std::chrono::steady_clock::now() >= deadline ||
        !PA_CONTEXT_IS_GOOD(pa_context_get_state(context_)))
      return false;
    if (pa_mainloop_iterate(mainloop_, 0, nullptr) < 0) return false;
    std::this_thread::sleep_for(kPollInterval);
  }
  return false;
}

std::string SpeakerCapturerLinux::DefaultSink(
    std::chrono::steady_clock::time_point deadline) {
  struct ServerResult {
    bool done = false;
    std::string sink;
  } server;
  pa_operation* operation = pa_context_get_server_info(
      context_,
      [](pa_context*, const pa_server_info* info, void* data) {
        auto& result = *static_cast<ServerResult*>(data);
        if (info && info->default_sink_name)
          result.sink = info->default_sink_name;
        result.done = true;
      },
      &server);
  const bool got_server = WaitOperation(operation, deadline) && server.done;
  return got_server ? server.sink : std::string{};
}

std::string SpeakerCapturerLinux::Monitor(const std::string& name, Deadline deadline,
                                          uint32_t* index) {
  if (name.empty()) return {};

  // Query the actual monitor name; a changed/default device need not follow
  // the "<sink>.monitor" naming convention.
  struct SinkResult {
    bool done = false;
    std::string monitor;
    uint32_t index = PA_INVALID_INDEX;
  } sink;
  pa_operation* operation = pa_context_get_sink_info_by_name(
      context_, name.c_str(),
      [](pa_context*, const pa_sink_info* info, int eol, void* data) {
        auto& result = *static_cast<SinkResult*>(data);
        if (info && info->monitor_source_name) {
          result.monitor = info->monitor_source_name;
          result.index = info->index;
        }
        if (eol != 0) result.done = true;
      },
      &sink);
  const bool got_sink =
      operation && PumpUntil([&] { return sink.done; }, deadline);
  ReleaseOperation(operation);
  if (index) *index = sink.index;
  return got_sink ? sink.monitor : std::string{};
}

// Complete server-side route changes even if Stop arrives while they are in flight.
// In particular we need the module index to reverse a partially completed start.
bool SpeakerCapturerLinux::WaitOperation(pa_operation* op, Deadline deadline) {
  if (!op) return false;
  while (pa_operation_get_state(op) == PA_OPERATION_RUNNING &&
         pa_context_get_state(context_) == PA_CONTEXT_READY &&
         std::chrono::steady_clock::now() < deadline) {
    if (pa_mainloop_iterate(mainloop_, 0, nullptr) < 0) break;
    std::this_thread::sleep_for(kPollInterval);
  }
  const bool done = pa_operation_get_state(op) == PA_OPERATION_DONE;
  ReleaseOperation(op);
  return done;
}

bool SpeakerCapturerLinux::SetDefaultSink(const std::string& name, Deadline deadline) {
  bool success = false;
  return WaitOperation(pa_context_set_default_sink(context_, name.c_str(),
      [](pa_context*, int ok, void* data) { *static_cast<bool*>(data) = ok; },
      &success), deadline) && success;
}

void SpeakerCapturerLinux::MovePlaybackStream(const pa_sink_input_info* input) {
  // Leave streams explicitly routed to another device alone.
  if (!input || input->sink != original_index_ || stop_flag_) return;
  pa_operation* op = pa_context_move_sink_input_by_name(context_, input->index,
      remote_sink_.c_str(), [](pa_context* context, int ok, void* data) {
        // A short-lived stream can disappear between enumeration and the move.
        if (!ok && pa_context_errno(context) != PA_ERR_NOENTITY)
          static_cast<SpeakerCapturerLinux*>(data)->routing_failed_ = true;
      }, this);
  if (op) pa_operation_unref(op);
  else routing_failed_ = true;
}

void SpeakerCapturerLinux::OnPlaybackStream(pa_context* context, const pa_sink_input_info* input,
                                            int eol, void* data) {
  auto& self = *static_cast<SpeakerCapturerLinux*>(data);
  if (eol < 0 && pa_context_errno(context) != PA_ERR_NOENTITY) self.routing_failed_ = true;
  self.MovePlaybackStream(input);
}

bool SpeakerCapturerLinux::RouteLocalOutput(Deadline deadline) {
  original_sink_ = DefaultSink(deadline);
  if (Monitor(original_sink_, deadline, &original_index_).empty()) return false;
  static std::atomic<unsigned> serial{0};
  remote_sink_ = "crossdesk_remote_" + std::to_string(getpid()) + "_" + std::to_string(++serial);
  const std::string args = "sink_name=" + remote_sink_ +
      " rate=48000 channels=2 sink_properties='device.description=CrossDesk "
      "device.class=abstract priority.session=-1'";
  if (!WaitOperation(pa_context_load_module(context_, "module-null-sink", args.c_str(),
          [](pa_context*, uint32_t id, void* data) {
            *static_cast<uint32_t*>(data) = id;
          }, &remote_module_), deadline) || remote_module_ == PA_INVALID_INDEX) return false;

  pa_context_set_subscribe_callback(context_, [](pa_context* ctx,
      pa_subscription_event_type_t event, uint32_t index, void* data) {
    if (event != (PA_SUBSCRIPTION_EVENT_SINK_INPUT | PA_SUBSCRIPTION_EVENT_NEW)) return;
    if (auto* op = pa_context_get_sink_input_info(ctx, index, OnPlaybackStream, data))
      pa_operation_unref(op);
  }, this);
  bool subscribed = false;
  if (!WaitOperation(pa_context_subscribe(context_, PA_SUBSCRIPTION_MASK_SINK_INPUT,
          [](pa_context*, int ok, void* data) { *static_cast<bool*>(data) = ok; },
          &subscribed), deadline) || !subscribed || !SetDefaultSink(remote_sink_, deadline))
    return false;
  // Some clients pin their existing playback stream to the old default.
  if (!WaitOperation(pa_context_get_sink_input_info_list(context_, OnPlaybackStream, this),
                     deadline)) return false;
  // Wait for the move replies triggered by the enumeration before starting capture.
  if (auto* pending = pa_context_drain(context_, nullptr, nullptr)) {
    if (!WaitOperation(pending, deadline)) return false;
  }
  return !routing_failed_;
}

void SpeakerCapturerLinux::RestoreLocalOutput() {
  if (remote_module_ == PA_INVALID_INDEX) return;
  pa_context_set_subscribe_callback(context_, nullptr, nullptr);
  if (pa_context_get_state(context_) == PA_CONTEXT_READY) {
    auto deadline = std::chrono::steady_clock::now() + kStartupTimeout;
    // Keep a new default explicitly selected by the user during the session.
    if (DefaultSink(deadline) == remote_sink_ && !SetDefaultSink(original_sink_, deadline))
      LOG_WARN("Original audio output is no longer available: {}", original_sink_);
    bool unloaded = false;
    if (!WaitOperation(pa_context_unload_module(context_, remote_module_,
            [](pa_context*, int ok, void* data) { *static_cast<bool*>(data) = ok; },
            &unloaded), std::chrono::steady_clock::now() + kStartupTimeout) || !unloaded)
      LOG_WARN("Could not unload remote audio sink {}", remote_sink_);
    // Unloading the sink returns its remaining streams to the current fallback.
  }
  remote_module_ = PA_INVALID_INDEX;
}

bool SpeakerCapturerLinux::Prepare() {
  const auto deadline = std::chrono::steady_clock::now() + kStartupTimeout;
  mainloop_ = pa_mainloop_new();
  if (!mainloop_) return false;
  const bool microphone = input_ == Input::microphone;
  context_ = pa_context_new(pa_mainloop_get_api(mainloop_),
      microphone ? "CrossDesk microphone capture" : "CrossDesk system audio");
  const auto flags = microphone ? PA_CONTEXT_NOAUTOSPAWN : PA_CONTEXT_NOFLAGS;
  if (!context_ ||
      pa_context_connect(context_, nullptr, flags, nullptr) < 0)
    return false;
  if (!PumpUntil(
          [&] { return pa_context_get_state(context_) == PA_CONTEXT_READY; },
          deadline))
    return false;

  if (!microphone && mute_local_output_ && !RouteLocalOutput(deadline)) return false;
  const std::string monitor = microphone ? std::string{} :
      Monitor(mute_local_output_ ? remote_sink_ : DefaultSink(deadline), deadline);
  if (!microphone && monitor.empty()) return false;

  // PulseAudio remixes the monitor to stereo, including native mono sinks.
  const pa_sample_spec spec{microphone ? PA_SAMPLE_S16NE : PA_SAMPLE_S16LE,
                            system_audio::kSampleRate,
                            static_cast<uint8_t>(microphone ? 1 : system_audio::kChannels)};
  frame_bytes_ = system_audio::kSamplesPerPacket * pa_frame_size(&spec);
  stream_ = pa_stream_new(context_, microphone ? "Microphone" : "System audio", &spec, nullptr);
  if (!stream_) return false;
  pa_stream_set_read_callback(
      stream_,
      [](pa_stream* stream, size_t, void* data) {
        static_cast<SpeakerCapturerLinux*>(data)->ReadAudio(stream);
      },
      this);
  pa_buffer_attr attr{};
  attr.maxlength = static_cast<uint32_t>(-1);
  attr.fragsize = static_cast<uint32_t>(frame_bytes_);
  const auto flags_record = static_cast<pa_stream_flags_t>(
      PA_STREAM_ADJUST_LATENCY | (mute_local_output_ ? PA_STREAM_DONT_MOVE : 0));
  if (pa_stream_connect_record(stream_, microphone ? nullptr : monitor.c_str(), &attr,
                               flags_record) < 0)
    return false;
  if (!PumpUntil(
          [&] {
            const auto state = pa_stream_get_state(stream_);
            return state == PA_STREAM_READY || !PA_STREAM_IS_GOOD(state);
          },
          deadline) ||
      pa_stream_get_state(stream_) != PA_STREAM_READY)
    return false;
  LOG_INFO("Audio capture ready: {}", pa_stream_get_device_name(stream_));
  return true;
}

void SpeakerCapturerLinux::Run() {
  const bool ready = Prepare();
  running_ = ready && !stop_flag_;
  {
    std::lock_guard<std::mutex> lock(state_mtx_);
    startup_success_ = running_;
    startup_done_ = true;
  }
  startup_wake_.notify_one();
  if (!ready && !stop_flag_) {
    LOG_ERROR(
        "PulseAudio capture startup failed or timed out: {}",
        context_ ? pa_strerror(pa_context_errno(context_)) : "no context");
  }
  while (running_ && !stop_flag_ && !routing_failed_) {
    if (pa_mainloop_iterate(mainloop_, 0, nullptr) < 0 ||
        pa_context_get_state(context_) != PA_CONTEXT_READY ||
        pa_stream_get_state(stream_) != PA_STREAM_READY)
      break;
    std::this_thread::sleep_for(kPollInterval);
  }
  running_ = false;
  Cleanup();
}

int SpeakerCapturerLinux::Start() {
  if (!inited_) return -1;
  if (IsRunning()) return 0;
  Stop();
  stop_flag_ = false;
  routing_failed_ = false;
  paused_ = false;
  {
    std::lock_guard<std::mutex> lock(state_mtx_);
    startup_done_ = false;
    startup_success_ = false;
  }
  mainloop_thread_ = std::thread([this] { Run(); });
  std::unique_lock<std::mutex> lock(state_mtx_);
  const bool started =
      startup_wake_.wait_for(lock, kStartupTimeout + std::chrono::seconds(1),
                             [&] { return startup_done_; }) &&
      startup_success_;
  lock.unlock();
  if (!started) {
    Stop();
    return -1;
  }
  return 0;
}

int SpeakerCapturerLinux::Stop() {
  stop_flag_ = true;
  if (mainloop_thread_.joinable()) mainloop_thread_.join();
  running_ = false;
  return 0;
}

int SpeakerCapturerLinux::Destroy() {
  Stop();
  cb_ = nullptr;
  inited_ = false;
  return 0;
}

void SpeakerCapturerLinux::ReadAudio(pa_stream* stream) {
  const void* data = nullptr;
  size_t size = 0;
  if (pa_stream_peek(stream, &data, &size) < 0 || size == 0) return;
  if (!paused_ && !stop_flag_ && cb_) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    while (size && !stop_flag_) {
      const size_t count = std::min(size, frame_bytes_ - filled_bytes_);
      if (bytes) {
        std::memcpy(frame_.data() + filled_bytes_, bytes, count);
        bytes += count;
      } else {
        // A PulseAudio hole has a duration. Preserve it as silence, even
        // when it starts or ends in the middle of an encoder frame.
        std::memset(frame_.data() + filled_bytes_, 0, count);
      }
      filled_bytes_ += count;
      size -= count;
      if (filled_bytes_ == frame_bytes_) {
        cb_(frame_.data(), filled_bytes_, "audio");
        filled_bytes_ = 0;
      }
    }
  } else {
    filled_bytes_ = 0;
  }
  // Drop holes and paused data too, otherwise the read queue cannot advance.
  pa_stream_drop(stream);
}

void SpeakerCapturerLinux::Cleanup() {
  if (stream_) {
    pa_stream_set_read_callback(stream_, nullptr, nullptr);
    pa_stream_disconnect(stream_);
    pa_stream_unref(stream_);
    stream_ = nullptr;
  }
  if (context_) {
    RestoreLocalOutput();
    pa_context_disconnect(context_);
    pa_context_unref(context_);
    context_ = nullptr;
  }
  if (mainloop_) {
    pa_mainloop_free(mainloop_);
    mainloop_ = nullptr;
  }
  filled_bytes_ = 0;
}

bool SpeakerCapturerLinux::IsRunning() const { return running_; }
int SpeakerCapturerLinux::Pause() {
  paused_ = true;
  return 0;
}
int SpeakerCapturerLinux::Resume() {
  paused_ = false;
  return 0;
}
}  // namespace crossdesk
