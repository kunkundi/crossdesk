/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MOBILE_MICROPHONE_H_
#define _MOBILE_MICROPHONE_H_

#include <minirtc.h>
#include <remote_action.h>
#include <stream_names.h>

#include <array>
#include <chrono>
#include <cstring>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace crossdesk::mobile_controller {

// The device callback only copies PCM. Encoding and peer access stay on the
// session executor. Discard a stalled executor's backlog before accepting more.
class MicrophoneSamples {
 public:
  static constexpr size_t kFrameBytes = 480 * sizeof(int16_t);
  using Clock = std::chrono::steady_clock;
  using Batch = std::array<char, kFrameBytes * 10>;
  void Push(const void* data, size_t bytes) {
    if (!data || !bytes || bytes % sizeof(int16_t)) return;
    if (bytes > pcm_.size()) {
      data = static_cast<const char*>(data) + (bytes - pcm_.size());
      bytes = pcm_.size();
    }
    std::lock_guard lock(mutex_);
    const auto now = Clock::now();
    if (used_ + bytes > pcm_.size() || now - last_ > std::chrono::milliseconds(100)) used_ = 0;
    std::memcpy(pcm_.data() + used_, data, bytes);
    used_ += bytes;
    last_ = now;
  }
  size_t Take(Batch& frames) {
    std::lock_guard lock(mutex_);
    if (Clock::now() - last_ > std::chrono::milliseconds(100)) used_ = 0;
    const size_t size = used_ / kFrameBytes * kFrameBytes;
    std::memcpy(frames.data(), pcm_.data(), size);
    used_ -= size;
    std::memmove(pcm_.data(), pcm_.data() + size, used_);
    return size;
  }
  void Clear() {
    std::lock_guard lock(mutex_);
    used_ = 0;
  }
 private:
  std::mutex mutex_;
  Batch pcm_{};
  size_t used_ = 0;
  Clock::time_point last_{};
};

// Start, Tick and Stop run on the peer's serial executor. Replies can arrive
// on an RTC callback thread, including before the request send returns.
template <typename Capture>
class MobileMicrophone {
 public:
  using Observer = std::function<void(uint32_t request, bool sharing, const char* error)>;
  using Clock = MicrophoneSamples::Clock;
  static constexpr const char* kConnectionError = "麦克风连接失败，点击重试";
  static constexpr const char* kLocalError = "无法使用本机麦克风。请检查默认输入设备和麦克风权限。";

  void Start(MiniRtcPeerPtr* peer, std::string target, uint32_t id, bool windows, Observer notify) {
    Stop();
    if (!id || !peer || target.empty()) { notify(id, false, kConnectionError); return; }
    {
      std::lock_guard lock(reply_mutex_);
      target_ = std::move(target);
      request_ = id;
    }
    peer_ = peer;
    notify_ = std::move(notify);
    deadline_ = Clock::now() + std::chrono::seconds(windows ? 150 : 5);
    if (!SendRequest(MicrophoneState::ready)) Finish(kConnectionError);
  }
  void Reply(std::string_view source, MicrophoneControl status) {
    std::lock_guard lock(reply_mutex_);
    if (request_ && status.request_id == request_ && source == target_) reply_ = status.state;
  }
  uint32_t request() const { return request_; }
  bool pending() const { return peer_ != nullptr; }
  int pollDelayMs() const { return recording_ ? 10 : 100; }

  void Tick() {
    if (!peer_) return;
    std::optional<MicrophoneState> reply;
    {
      std::lock_guard lock(reply_mutex_);
      reply = std::exchange(reply_, std::nullopt);
    }
    if (reply) {
      switch (*reply) {
        case MicrophoneState::off: Finish(""); return;
        case MicrophoneState::busy: Finish("另一会话正在共享麦克风，请稍后重试"); return;
        case MicrophoneState::unavailable:
          Finish("被控电脑的虚拟麦克风不可用。请检查该电脑的音频设备后重试。"); return;
        case MicrophoneState::ready:
          if (!recording_) {
            if (!capture_.Start()) { Finish(kLocalError); return; }
            recording_ = true;
            deadline_ = Clock::now() + std::chrono::seconds(3);
          }
          break;
      }
    }
    if (recording_) {
      alignas(int16_t) MicrophoneSamples::Batch frames;
      const auto size = capture_.Take(frames);
      for (size_t i = 0; i < size; i += MicrophoneSamples::kFrameBytes) {
        MiniRtcAudioFrame frame{};
        frame.data = frames.data() + i;
        frame.size = MicrophoneSamples::kFrameBytes;
        frame.captured_timestamp = MiniRtcGetSystemTimeMicros(peer_);
        if (MiniRtcSendAudioFrameToPeer(peer_, &frame, kMicrophoneStream, target_.data(), target_.size()) != 0) {
          Finish(kConnectionError); return;
        }
      }
      if (size) {
        deadline_ = Clock::now() + std::chrono::seconds(3);
        if (!sharing_) { sharing_ = true; notify_(request_, true, ""); }
      }
    }
    if (Clock::now() >= deadline_) Finish(recording_ ? kLocalError : kConnectionError);
  }

  void Stop() {
    if (!peer_) return;
    capture_.Stop();
    capture_.Clear();
    SendRequest(MicrophoneState::off);
    {
      std::lock_guard lock(reply_mutex_);
      request_ = 0;
      reply_.reset();
      target_.clear();
    }
    recording_ = sharing_ = false;
    peer_ = nullptr;
    notify_ = {};
  }

 private:
  bool SendRequest(MicrophoneState state) {
    RemoteAction action{};
    action.type = microphone_request;
    action.microphone = {request_, state};
    const auto message = action.to_json();
    return MiniRtcSendReliableDataFrameToPeer(peer_, message.data(), message.size(), kControlStream,
                                              target_.data(), target_.size()) == 0;
  }
  void Finish(const char* error) {
    auto notify = std::move(notify_);
    const auto id = request_;
    Stop();
    notify(id, false, error);
  }
  Capture capture_;
  MiniRtcPeerPtr* peer_ = nullptr;
  bool recording_ = false;
  bool sharing_ = false;
  Clock::time_point deadline_{};
  Observer notify_;
  std::mutex reply_mutex_;
  uint32_t request_ = 0;
  std::string target_;
  std::optional<MicrophoneState> reply_;
};
}  // namespace crossdesk::mobile_controller

#endif
