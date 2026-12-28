#include <libyuv.h>
#include <display_stream_id.h>
#include <system_audio_stream.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string_view>
#include <string>
#include <vector>

#include "nv12_scaler.h"
#include "platform/video_renderer.h"
#include "runtime/gui_runtime.h"
#include "runtime/peer_event_handler.h"

namespace crossdesk {
namespace {

constexpr auto kBackgroundSnapshotInterval = std::chrono::seconds(1);

const MiniRtcNativeVideoFrame* GetNativeVideoFrame(const MiniRtcVideoFrame* frame) {
  if (!frame || !frame->native_frame) {
    return nullptr;
  }
  const auto* native = frame->native_frame;
  return native->struct_size >=
                     static_cast<uint32_t>(sizeof(MiniRtcNativeVideoFrame)) &&
                 native->owner && native->copy_to_nv12
             ? native
             : nullptr;
}

}  // namespace

void PeerEventHandler::OnReceiveVideoBuffer(
    const MiniRtcVideoFrame* video_frame, const char* user_id, size_t user_id_size,
    const char* src_id, size_t src_id_size, void* user_data) {
  auto* handler = static_cast<PeerEventHandler*>(user_data);
  if (!handler) return;
  auto callback = handler->EnterCallback();
  if (!callback || !handler->DataAllowed()) return;
  GuiRuntime* runtime = &handler->owner_;
  if (!video_frame) {
    return;
  }

  std::string remote_id = handler->ConnectionKey(user_id, user_id_size);
  auto props = runtime->FindRemoteSession(remote_id);
  if (!props || props->peer_events_.get() != handler) return;

  if (props->connection_established_) {
    const auto source = src_id ? std::string_view(src_id, src_id_size) : std::string_view{};
    const auto* native = GetNativeVideoFrame(video_frame);
    const int width = native ? native->width : video_frame->width;
    const int height = native ? native->height : video_frame->height;
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384 || (width & 1) || (height & 1))
      return;
    const size_t frame_size = static_cast<size_t>(width) * height * 3 / 2;
    const auto* pixels = reinterpret_cast<const uint8_t*>(video_frame->data);
    if (!native && (!pixels || video_frame->size < frame_size)) return;
    props->stream_liveness_.Received();
    // A reset drains callbacks already publishing a frame before clearing
    // the CPU buffers, gallery and native renderer together.
    std::shared_lock capture_lock(props->capture_delivery_mutex_);
    if (!props->connection_established_ || props->CapturePaused()) return;
    if (video_frame->received_timestamp && video_frame->received_timestamp < props->capture_since_us_)
      return;
    if (props->capture_state_ == GuiRuntime::RemoteSession::CaptureState::WaitingForFrame) {
      const int display = props->capture_display_;
      if (display >= 0 && source != props->displays_.Stream(display)) return;
    }
    const uint64_t sequence = ++props->video_input_sequence_;
    const int selected = props->display_windows_.Deliver(source, *video_frame);
    if (selected < 0) return;
    props->received_display_ = selected;
    const auto timing_now = VideoLatencyFrame::Clock::now();
    // Pair the clocks before preview conversion so its cost is included.
    const auto local_now_us = MiniRtcGetSystemTimeMicros(
        handler->BoundPeer(props->peer_));
    props->received_video_stats_.Record(width, height, timing_now);
    // Convert only visible thumbnails, off the UI thread. A session retains
    // one latest RGBA image, not an unbounded queue of frames.
    const int preview_width = props->gallery_preview_width_.load();
    // Multiple video streams may decode concurrently for the same session.
    // Serialize access to the shared conversion buffers. Visible previews
    // consume incoming frames at the negotiated interactive cadence.
    if (preview_width > 0) {
      std::lock_guard conversion_lock(props->gallery_conversion_mutex_);
      const auto gallery_timing = props->gallery_video_latency_->Frame(
          video_frame->captured_timestamp, local_now_us, timing_now);
      const auto* data = pixels;
      if (native) {
        props->gallery_nv12_.resize(frame_size);
        auto* buffer = props->gallery_nv12_.data();
        data = native->copy_to_nv12(native->owner, buffer, frame_size) == 0 ? buffer : nullptr;
      }
      if (data) {
        const double scale = std::min(
            {1.0, double(preview_width) / width, double(preview_width) / height});
        const int dw = std::max(2, int(width * scale) & ~1);
        const int dh = std::max(2, int(height * scale) & ~1);
        auto& scaled = props->gallery_scaled_;
        scaled.resize(static_cast<size_t>(dw) * dh * 3 / 2);
        if (ScaleNv12ViaI420(data, width, data + width * height, width, width, height, scaled.data(),
                             dw, scaled.data() + dw * dh, dw, dw, dh,
                             libyuv::kFilterBilinear,
                             &props->gallery_scratch_) == 0) {
          auto rgba = std::make_shared<std::vector<unsigned char>>(
              static_cast<size_t>(dw) * dh * 4);
          if (libyuv::NV12ToABGR(scaled.data(), dw, scaled.data() + dw * dh,
                                 dw, rgba->data(), dw * 4, dw, dh) == 0) {
            std::lock_guard lock(props->gallery_frame_mutex_);
            props->gallery_rgba_ = std::move(rgba);
            props->gallery_width_ = dw;
            props->gallery_height_ = dh;
            props->gallery_display_ = selected;
            props->gallery_frame_at_ = timing_now;
            props->gallery_frame_timing_ = gallery_timing;
            ++props->gallery_sequence_;
          }
        }
      }
    }
    // A wall-only session does not need a second full-resolution CPU buffer.
    if (props->wall_managed_ && !props->stream_window_open_) {
      {
        std::lock_guard lock(props->video_frame_mutex_);
        props->video_width_ = width;
        props->video_height_ = height;
      }
      props->streaming_ = true;
      return;
    }
    const auto timing = props->video_latency_->Frame(
        video_frame->captured_timestamp, local_now_us, timing_now);
    // Native presentation and the CPU fallback publish the same metadata
    // under video_frame_mutex_ after discarding superseded conversions.
    const auto publish_frame = [&] {
      if (props->video_width_ != width || props->video_height_ != height)
        props->render_rect_dirty_ = true;
      props->video_width_ = width;
      props->video_height_ = height;
      props->video_frame_sequence_ = sequence;
      props->streaming_ = true;
    };
    bool background_snapshot_only = false;
    auto native_renderer = props->GetVideoRenderer();
    if (native_renderer && native_renderer->IsActive()) {
      VideoRenderer::SubmitResult submit_result =
          VideoRenderer::SubmitResult::failed;
      if (native) {
        submit_result =
            native_renderer->SubmitNativeFrame(remote_id, *native, timing);
        // A CPU NV12 native frame is valid MiniRTC input, but the macOS Metal
        // fast path only accepts CVPixelBuffer. Materialize it when that path
        // rejects a software decoder's descriptor. This also supports peers
        // using CPU decoding when their platform hardware decoder is unavailable.
        if (submit_result == VideoRenderer::SubmitResult::failed &&
            native->type == MiniRtcNativeVideoFrameCpuNv12) {
          // Different display decoders may overlap while switching screens.
          thread_local std::vector<uint8_t> fallback;
          if (fallback.size() != frame_size) fallback.resize(frame_size);
          if (native->copy_to_nv12(native->owner, fallback.data(),
                                   fallback.size()) == 0) {
            submit_result = native_renderer->SubmitNv12(
                remote_id, fallback.data(), frame_size, width, height, timing);
          }
        }
      } else {
        submit_result = native_renderer->SubmitNv12(
            remote_id, pixels, frame_size, width, height, timing);
      }
      if (submit_result == VideoRenderer::SubmitResult::submitted) {
        std::unique_lock lock(props->video_frame_mutex_);
        if (sequence <= props->video_frame_sequence_ ||
            !props->connection_established_) return;
        // Do not let an old CPU thumbnail override the renderer's close snapshot.
        props->ClearVideoBuffersLocked();
        publish_frame();
        lock.unlock();
        runtime->NotifyVideoFrameReady(*props);
        return;
      }
      if (submit_result == VideoRenderer::SubmitResult::dropped ||
          (submit_result == VideoRenderer::SubmitResult::failed &&
           native_renderer->IsActive())) {
        // Keep presenting the last native frame. A later decoded frame can
        // reuse an active renderer. If rendering disabled it concurrently,
        // continue below to materialize this frame for the CPU fallback.
        props->streaming_ = true;
        return;
      }
      if (submit_result == VideoRenderer::SubmitResult::not_selected) {
        background_snapshot_only = true;
      }
    }
    {
      std::unique_lock lock(props->video_frame_mutex_);
      if (sequence <= props->video_frame_sequence_ ||
          !props->connection_established_) return;
      const auto now = std::chrono::steady_clock::now();
      if (background_snapshot_only && props->thumbnail_frame_ &&
          !props->thumbnail_frame_->empty() &&
          props->background_snapshot_time_ !=
              std::chrono::steady_clock::time_point{} &&
          now - props->background_snapshot_time_ <
              kBackgroundSnapshotInterval) {
        props->streaming_ = true;
        return;
      }

      // The presenter can keep reading the front buffer during GPU readback
      // or a full desktop copy. Reuse only a buffer with no readers.
      auto next = std::move(props->back_frame_);
      lock.unlock();
      if (!next || next.use_count() != 1) {
        next = std::make_shared<std::vector<unsigned char>>(frame_size);
      } else {
        next->resize(frame_size);
      }
      if (native) {
        if (native->copy_to_nv12(native->owner, next->data(), frame_size) != 0) return;
      } else {
        std::memcpy(next->data(), pixels, frame_size);
      }

      lock.lock();
      if (sequence <= props->video_frame_sequence_ ||
          !props->connection_established_) return;
      props->back_frame_ = std::move(props->front_frame_);
      props->front_frame_ = std::move(next);
      props->video_frame_timing_ = timing;
      props->thumbnail_frame_ = props->front_frame_;
      props->thumbnail_width_ = width;
      props->thumbnail_height_ = height;
      if (background_snapshot_only) {
        props->background_snapshot_time_ = now;
      }
      publish_frame();
    }

    if (background_snapshot_only) {
      return;
    }
    runtime->NotifyVideoFrameReady(*props);
  }
}

void PeerEventHandler::OnReceiveAudioBuffer(
    const char* data, size_t size, const char* user_id, size_t user_id_size,
    const char* src_id, size_t src_id_size, void* user_data) {
  auto* handler = static_cast<PeerEventHandler*>(user_data);
  if (!handler) return;
  auto callback = handler->EnterCallback();
  if (!callback || !handler->DataAllowed()) return;
  GuiRuntime* runtime = &handler->owner_;
  if (src_id && std::string_view(src_id, src_id_size) == kMicrophoneStream) {
#ifdef _WIN32
    runtime->CountEndpointPayload(handler->ConnectionKey(user_id, user_id_size), handler->endpoint_epoch_, false, true, size);
#endif
    runtime->ReceiveMicrophoneAudio(handler->ConnectionKey(user_id, user_id_size),
                                    handler, data, size);
    return;
  }
  if (runtime->unattended_host_ || !system_audio::IsSystemStream(src_id, src_id_size)) {
    return;
  }

  std::lock_guard delivery_lock(runtime->audio_delivery_mutex_);
  const auto session =
      runtime->FindRemoteSession(handler->ConnectionKey(user_id, user_id_size));
  if (!session || session->closing_ || !session->audio_allowed_.load()) return;

  runtime->devices_.PushAudio(session->remote_id_, data, size);
}

}  // namespace crossdesk
