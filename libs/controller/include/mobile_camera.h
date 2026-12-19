/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-18
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MOBILE_CAMERA_H_
#define _MOBILE_CAMERA_H_

#include <minirtc.h>
#include <remote_action.h>
#include <stream_names.h>
#include "camera_frames.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace crossdesk::mobile_controller {

// Default transport: control requests travel on the reliable control stream
// and NV12 frames go to the peer's registered camera video stream.
class MiniRtcCameraTransport {
 public:
  using Peer = MiniRtcPeerPtr*;
  static bool SendControl(Peer peer, const std::string& target,
                          const std::string& message) {
    return MiniRtcSendReliableDataFrameToPeer(peer, message.data(), message.size(),
                                              kControlStream, target.data(),
                                              target.size()) == 0;
  }
  static int SendFrame(Peer peer, const std::string& target, const CameraFrame& frame) {
    MiniRtcVideoFrame video{};
    video.data = reinterpret_cast<const char*>(frame.nv12.data());
    video.size = frame.nv12.size();
    video.width = frame.width;
    video.height = frame.height;
    video.captured_timestamp = MiniRtcGetSystemTimeMicros(peer);
    return MiniRtcSendVideoFrameToPeer(peer, &video, kCameraStream, target.data(),
                                       target.size());
  }
};

// Start, Tick, Reply and Stop follow mobile_microphone.h: Start/Tick/Stop run on
// the peer's serial executor; Reply may arrive on an RTC callback thread.
// Capture never begins until the host answers camera_status{ready} for the
// current request and target, and frames are only sent after that admission.
// The camera thread (PushFrame) only touches the single-slot mailbox.
template <typename Frames = CameraFrames, typename Transport = MiniRtcCameraTransport,
          typename Clock = std::chrono::steady_clock>
class MobileCamera {
 public:
  using Peer = typename Transport::Peer;
  using TimePoint = typename Clock::time_point;
  using Observer = std::function<void(uint32_t request, bool capturing, bool sharing,
                                      const char* error)>;
  static constexpr const char* kConnectionError = "无法连接摄像头共享，点击重试";
  static constexpr const char* kLocalError =
      "无法使用默认摄像头。请检查摄像头是否被占用，并确认已授予相机权限。";
  static constexpr const char* kBusyError = "另一会话正在共享摄像头，请稍后重试";
  static constexpr const char* kUnavailableError =
      "被控电脑的虚拟摄像头不可用。请检查被控端是否支持摄像头映射后重试。";
  static constexpr auto kReplyTimeout = std::chrono::seconds(15);
  static constexpr auto kFrameTimeout = std::chrono::seconds(3);

  void Start(Peer peer, std::string target, uint32_t id, Observer notify) {
    Stop();
    if (!id || !peer || target.empty()) {
      if (notify) notify(id, false, false, kConnectionError);
      return;
    }
    frames_.Clear();
    {
      std::lock_guard lock(reply_mutex_);
      target_ = std::move(target);
      request_.store(id);
    }
    peer_ = peer;
    notify_ = std::move(notify);
    admitted_ = false;
    sharing_ = false;
    deadline_ = Clock::now() + kReplyTimeout;
    if (!SendRequest(CameraState::ready)) Finish(kConnectionError);
  }

  // Accepts only a status from the current target for the current request.
  void Reply(std::string_view source, CameraControl status) {
    std::lock_guard lock(reply_mutex_);
    const auto current = request_.load();
    if (current && status.request_id == current && source == target_)
      reply_ = status.state;
  }

  // Called by the camera/JNI thread. A frame is accepted only while its
  // request id matches; Stop clears the mailbox after invalidating the id.
  bool PushFrame(uint32_t request, const void* nv12, size_t bytes, uint32_t width,
                 uint32_t height, uint64_t captured_us) {
    if (!request) return false;
    std::lock_guard lock(reply_mutex_);
    if (request != request_.load()) return false;
    return frames_.Push(nv12, bytes, width, height, captured_us);
  }

  uint32_t request() const { return request_.load(); }
  bool pending() const { return peer_ != Peer{}; }
  bool admitted() const { return admitted_; }
  bool sharing() const { return sharing_; }
  int pollDelayMs() const { return admitted_ ? 10 : 100; }

  void Tick() {
    if (!peer_) return;
    std::optional<CameraState> reply;
    {
      std::lock_guard lock(reply_mutex_);
      reply = std::exchange(reply_, std::nullopt);
    }
    if (reply) {
      switch (*reply) {
        case CameraState::off: Finish(""); return;
        case CameraState::busy: Finish(kBusyError); return;
        case CameraState::unavailable: Finish(kUnavailableError); return;
        case CameraState::ready:
          if (!admitted_) {
            admitted_ = true;
            const auto id = request_.load();
            deadline_ = Clock::now() + kFrameTimeout;
            if (notify_) notify_(id, true, false, "");
            // The observer may synchronously cancel or replace this request.
            if (!peer_ || request_.load() != id) return;
          }
          break;
      }
    }
    if (!admitted_) {
      if (Clock::now() >= deadline_) Finish(kConnectionError);
      return;
    }
    if (frames_.Take(frame_)) {
      if (Transport::SendFrame(peer_, target_, frame_) != 0) {
        Finish(kConnectionError);
        return;
      }
      deadline_ = Clock::now() + kFrameTimeout;
      if (!sharing_) {
        sharing_ = true;
        const auto id = request_.load();
        if (notify_) notify_(id, true, true, "");
        if (!peer_ || request_.load() != id) return;
      }
    }
    if (Clock::now() >= deadline_) Finish(kLocalError);
  }

  void Stop() {
    if (!peer_) return;
    frames_.Clear();
    SendRequest(CameraState::off);
    {
      std::lock_guard lock(reply_mutex_);
      request_.store(0);
      reply_.reset();
      target_.clear();
    }
    admitted_ = false;
    sharing_ = false;
    peer_ = Peer{};
    notify_ = {};
    // Any frame accepted just before the id was invalidated is dropped too.
    frames_.Clear();
    frame_ = CameraFrame{};
  }

 private:
  bool SendRequest(CameraState state) {
    RemoteAction action{};
    action.type = camera_request;
    action.camera = {request_.load(), state};
    const auto message = action.to_json();
    if (message.empty()) return false;
    return Transport::SendControl(peer_, target_, message);
  }

  void Finish(const char* error) {
    auto notify = std::move(notify_);
    const auto id = request_.load();
    Stop();
    if (notify) notify(id, false, false, error ? error : "");
  }

  Frames frames_;
  CameraFrame frame_;
  Peer peer_{};
  bool admitted_ = false;
  bool sharing_ = false;
  TimePoint deadline_{};
  Observer notify_;
  std::mutex reply_mutex_;
  std::atomic<uint32_t> request_{0};
  std::string target_;
  std::optional<CameraState> reply_;
};

}  // namespace crossdesk::mobile_controller

#endif
