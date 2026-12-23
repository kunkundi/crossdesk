#include "speaker_capture_controller.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <system_audio_format.h>
#include <thread>
#include <utility>

#include "rd_log.h"

namespace crossdesk {
namespace {
using AudioFrame = std::array<int16_t, system_audio::kSamplesPerPacket * system_audio::kChannels>;

class CaptureQueue {
 public:
  void Push(const unsigned char* data, size_t size) {
    // Keep the most recent 80 ms if delivery stalls. The producer never
    // waits for space, and a large native callback takes bounded copy time.
    const size_t count = std::min(size, bytes_.size());
    data += size - count;
    const size_t first = std::min(count, bytes_.size() - write_);
    std::memcpy(bytes_.data() + write_, data, first);
    std::memcpy(bytes_.data(), data + first, count - first);
    write_ = (write_ + count) % bytes_.size();
    queued_ = std::min(bytes_.size(), queued_ + count);
  }

  bool HasFrame() const { return queued_ >= sizeof(AudioFrame); }

  void Pop(AudioFrame& frame) {
    const size_t read = (write_ + bytes_.size() - queued_) % bytes_.size();
    const size_t first = std::min(sizeof(frame), bytes_.size() - read);
    auto* dest = reinterpret_cast<unsigned char*>(frame.data());
    std::memcpy(dest, bytes_.data() + read, first);
    std::memcpy(dest + first, bytes_.data(), sizeof(frame) - first);
    queued_ -= sizeof(frame);
  }

  void Clear() { queued_ = 0; }

 private:
  std::array<unsigned char, 8 * sizeof(AudioFrame)> bytes_{};
  size_t write_ = 0;
  size_t queued_ = 0;
};
}  // namespace

struct SpeakerCaptureController::State {
  Factory factory;
  RetryPolicy policy;
  std::mutex mutex;
  std::condition_variable wake;
  bool enabled = false;
  std::function<bool()> needed;
  bool shutdown = false;
  Options options;
  bool muted_capture_in_flight = false;
  std::atomic<bool> mute_failed{false};
  uint64_t generation = 0;
  std::atomic<bool> running{false};

  CaptureQueue queue;
  SpeakerCapturer::speaker_data_cb callback;
  std::condition_variable delivery_idle;
  uint64_t delivering_attempt = 0;
  uint64_t callback_attempt = 0;

  void StopIfIdle() {
    if (!enabled || !needed || needed()) return;
    enabled = false;
    running = false;
    mute_failed = false;
    ++generation;
    wake.notify_one();
  }

  void DeliverFrame(std::unique_lock<std::mutex>& lock) {
    AudioFrame frame;
    queue.Pop(frame);
    if (!callback) return;
    delivering_attempt = callback_attempt;
    lock.unlock();
    callback(reinterpret_cast<unsigned char*>(frame.data()), sizeof(frame), "audio");
    lock.lock();
    delivering_attempt = 0;
    delivery_idle.notify_all();
  }
};

SpeakerCaptureController::SpeakerCaptureController(
    Factory factory, SpeakerCapturer::speaker_data_cb cb)
    : SpeakerCaptureController(std::move(factory), std::move(cb),
                               RetryPolicy{}) {}

SpeakerCaptureController::SpeakerCaptureController(
    Factory factory, SpeakerCapturer::speaker_data_cb cb, RetryPolicy policy)
    : state_(std::make_shared<State>()) {
  state_->factory = std::move(factory);
  state_->callback = std::move(cb);
  policy.max_attempts = std::max(1u, policy.max_attempts);
  state_->policy = policy;
  // The worker owns only shared state, never this/controller/GUI. Even a
  // driver stuck inside a native API cannot block shutdown or outlive an
  // unguarded callback target. There is at most one worker per controller.
  std::thread([state = state_] { Run(state); }).detach();
}

SpeakerCaptureController::~SpeakerCaptureController() { Shutdown(); }

void SpeakerCaptureController::SetEnabled(bool enabled, std::function<bool()> needed) {
  std::unique_lock lock(state_->mutex);
  if (!state_->shutdown) state_->needed = std::move(needed);
  if (!state_->shutdown && state_->enabled != enabled) {
    state_->enabled = enabled;
    state_->mute_failed = false;
    ++state_->generation;
    if (!enabled) state_->running = false;
    state_->wake.notify_one();
  }
  if (!enabled && state_->delivering_attempt) {
    const auto revoked = state_->delivering_attempt;
    state_->delivery_idle.wait(lock, [&] { return state_->delivering_attempt != revoked; });
  }
}

void SpeakerCaptureController::StopIfIdle() {
  std::lock_guard lock(state_->mutex);
  state_->StopIfIdle();
}

void SpeakerCaptureController::SetOptions(Options options) {
  std::lock_guard lock(state_->mutex);
  if (state_->shutdown ||
      (state_->options.mute_local_output == options.mute_local_output &&
       state_->options.capture_all_outputs == options.capture_all_outputs)) return;
  // Changing the capture scope must also invalidate queued and late audio.
  state_->options = options;
  state_->mute_failed = false;
  ++state_->generation;
  state_->wake.notify_all();
}

bool SpeakerCaptureController::IsRunning() const { return state_->running; }

bool SpeakerCaptureController::TakeMuteFailure() {
  return state_->mute_failed.exchange(false);
}

void SpeakerCaptureController::Shutdown() {
  std::unique_lock lock(state_->mutex);
  state_->shutdown = true;
  state_->enabled = false;
  state_->running = false;
  state_->delivery_idle.wait(lock, [&] { return !state_->delivering_attempt; });
  state_->callback = nullptr;
  state_->wake.notify_all();
  // Allow the native worker to restore the user's output before process exit.
  if (!state_->wake.wait_for(lock, std::chrono::seconds(5),
                             [&] { return !state_->muted_capture_in_flight; }))
    LOG_WARN("Timed out restoring local audio output");
}

void SpeakerCaptureController::Run(const std::shared_ptr<State>& state) {
  uint64_t callback_attempt = 0;
  std::unique_lock<std::mutex> lock(state->mutex);
  while (!state->shutdown) {
    state->wake.wait(lock, [&] { return state->shutdown || state->enabled; });
    if (state->shutdown) break;
    const uint64_t generation = state->generation;
    const auto cancelled = [&] {
      if (state->generation == generation) state->StopIfIdle();
      return state->shutdown || !state->enabled || state->generation != generation;
    };

    for (unsigned attempt = 1; !cancelled(); ++attempt) {
      const uint64_t current_attempt = ++callback_attempt;
      state->callback_attempt = current_attempt;
      const auto options = state->options;
      state->muted_capture_in_flight = options.mute_local_output;
      lock.unlock();
      auto capturer = state->factory();
      std::weak_ptr<State> weak = state;
      auto callback = [weak, generation, current_attempt](unsigned char* data,
                                                         size_t size, const char*) {
        if (!data || !size || size % system_audio::kBytesPerFrame) return;
        if (auto current = weak.lock()) {
          std::lock_guard lock(current->mutex);
          if (current->shutdown || current->generation != generation ||
              current->callback_attempt != current_attempt) return;
          const bool had_frame = current->queue.HasFrame();
          current->queue.Push(data, size);
          if (!had_frame && current->queue.HasFrame()) current->wake.notify_one();
        }
      };
      if (capturer) {
        capturer->SetMuteLocalOutput(options.mute_local_output);
        capturer->SetCaptureAllOutputs(options.capture_all_outputs);
      }
      const bool initialized = capturer && capturer->Init(callback) == 0;
      lock.lock();
      const bool should_start = initialized && !cancelled();
      lock.unlock();
      const bool started = should_start && capturer->Start() == 0;
      lock.lock();
      if (started && !cancelled()) {
        state->running = true;
        LOG_INFO("System audio capture started (attempt {}, mute local output: {})",
                 attempt, options.mute_local_output);
        const auto stable_after = std::chrono::steady_clock::now() + state->policy.initial_delay;
        auto next_health_check = std::chrono::steady_clock::now() + state->policy.health_interval;
        while (!cancelled()) {
          state->wake.wait_until(lock, next_health_check, [&] {
            return cancelled() || state->queue.HasFrame();
          });
          if (cancelled()) break;
          const auto now = std::chrono::steady_clock::now();
          if (now >= next_health_check) {
            lock.unlock();
            const bool healthy = capturer->RefreshCapture();
            lock.lock();
            if (!healthy) {
              LOG_WARN("System audio capture stopped unexpectedly");
              break;
            }
            if (now >= stable_after) attempt = 1;
            next_health_check = now + state->policy.health_interval;
            if (cancelled()) break;
          }
          if (state->queue.HasFrame()) state->DeliverFrame(lock);
        }
      }
      state->callback_attempt = 0;
      state->queue.Clear();
      state->running = false;
      lock.unlock();
      // Recreate on every attempt/reconnection to discard stale displays,
      // PulseAudio sources and invalidated WASAPI devices.
      if (capturer) capturer->Destroy();
      capturer.reset();
      lock.lock();
      state->muted_capture_in_flight = false;
      state->wake.notify_all();
      if (cancelled()) break;
      if (attempt >= state->policy.max_attempts) {
        LOG_ERROR(
            "System audio capture disabled after {} attempts; toggle audio "
            "or reconnect to retry",
            attempt);
        state->mute_failed = options.mute_local_output;
        state->wake.wait(lock, cancelled);
        break;
      }
      const auto delay =
          state->policy.initial_delay * (1u << std::min(attempt - 1, 5u));
      LOG_WARN("System audio capture failed (attempt {}); retry in {} ms",
               attempt, delay.count());
      state->wake.wait_for(lock, delay, cancelled);
    }
  }
}

}  // namespace crossdesk
