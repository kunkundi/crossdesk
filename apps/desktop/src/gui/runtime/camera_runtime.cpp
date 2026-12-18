#include "runtime/gui_runtime.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include <libyuv.h>

#include "rd_log.h"
#include "stb_image.h"
#ifdef _WIN32
#include "local_host_channel.h"
#endif

namespace crossdesk {
namespace {

constexpr auto kCameraReplyTimeout = std::chrono::seconds(15);

int SendCameraRequest(gui_detail::RemoteSession& session, CameraControl request) {
  auto events = session.peer_events_;
  if (!session.peer_ || !events || !events->DataAllowed()) return -1;
  auto lease = events->EnterCallback();
  if (!lease) return -1;
  RemoteAction action{};
  action.type = ControlType::camera_request;
  action.camera = request;
  const auto message = action.to_json();
  const auto wire_id = events->WireId(session.remote_id_);
  return PeerSendReliableDataFrameToPeer(session.peer_, message.data(), message.size(),
      kControlStream, wire_id.data(), wire_id.size());
}

const MiniRtcNativeVideoFrame* GetNativeCameraFrame(const MiniRtcVideoFrame* frame) {
  if (!frame || !frame->native_frame) return nullptr;
  const auto* native = frame->native_frame;
  return native->struct_size >= sizeof(MiniRtcNativeVideoFrame) &&
                 native->owner && native->copy_to_nv12
             ? native
             : nullptr;
}

}  // namespace

void GuiRuntime::ToggleCamera(const std::shared_ptr<RemoteSession>& session) {
  if (camera_target_ == session) {
    StopCamera();
    return;
  }
  if (!session || session->view_only_ || session->closing_ || !session->stream_window_open_ ||
      !session->camera_supported_ || session->connection_status_ != MiniRtcConnectionConnected)
    return;

  StopCamera();
  camera_target_ = session;
  if (++next_camera_request_ == 0) ++next_camera_request_;
  {
    std::lock_guard lock(session->camera_reply_mutex_);
    session->camera_request_id_ = next_camera_request_;
    session->camera_reply_.reset();
  }
  session->camera_ui_ = RemoteSession::CameraUi::waiting;
  camera_reply_deadline_ = std::chrono::steady_clock::now() + kCameraReplyTimeout;
  if (SendCameraRequest(*session, {next_camera_request_, CameraState::ready}) != 0)
    StopCamera(RemoteSession::CameraUi::connection_error);
}

void GuiRuntime::StopCamera(RemoteSession::CameraUi result) {
  const auto session = std::exchange(camera_target_, {});
  if (!session) return;
  camera_capture_.Stop();
  camera_capture_started_ = false;
  session->camera_ui_ = result;
  uint32_t id;
  {
    std::lock_guard lock(session->camera_reply_mutex_);
    id = std::exchange(session->camera_request_id_, 0);
    session->camera_reply_.reset();
  }
  if (id && !session->closing_ && session->connection_status_ == MiniRtcConnectionConnected)
    SendCameraRequest(*session, {id, CameraState::off});
}

void GuiRuntime::TickCamera() {
  const auto session = camera_target_;
  if (!session) return;
  using Ui = RemoteSession::CameraUi;
  if (!session->camera_supported_ || !session->stream_window_open_ ||
      session->closing_ || session->connection_status_ != MiniRtcConnectionConnected) {
    StopCamera();
    return;
  }

  std::optional<CameraState> reply;
  {
    std::lock_guard lock(session->camera_reply_mutex_);
    reply = session->camera_request_id_ == 0 ? CameraState::off
            : std::exchange(session->camera_reply_, std::nullopt);
  }
  if (reply && *reply != CameraState::ready) {
    StopCamera(*reply == CameraState::busy ? Ui::busy :
               *reply == CameraState::unavailable ? Ui::remote_error : Ui::off);
    return;
  }
  if (!camera_capture_started_) {
    if (!reply) {
      if (std::chrono::steady_clock::now() >= camera_reply_deadline_)
        StopCamera(Ui::connection_error);
      return;
    }
    if (!camera_capture_.Start()) {
      LOG_WARN("Cannot start camera recording: {}", camera_capture_.error());
      StopCamera(Ui::local_error);
      return;
    }
    camera_capture_started_ = true;
  }

  const auto events = session->peer_events_;
  if (!events || !events->DataAllowed() || !session->peer_) {
    StopCamera();
    return;
  }
  auto lease = events->EnterCallback();
  if (!lease) {
    StopCamera();
    return;
  }
  const auto wire_id = events->WireId(session->remote_id_);
  bool sent = true;
  const bool captured = camera_capture_.Drain(
      [&](const uint8_t* nv12, size_t size, uint32_t width, uint32_t height) {
        if (!sent) return;
        MiniRtcVideoFrame frame{};
        frame.data = reinterpret_cast<const char*>(nv12);
        frame.size = size;
        frame.width = width;
        frame.height = height;
        frame.captured_timestamp = MiniRtcGetSystemTimeMicros(session->peer_);
        sent = PeerSendVideoFrameToPeer(session->peer_, &frame, kCameraStream,
                                        wire_id.data(), wire_id.size()) == 0;
        if (sent) session->camera_ui_ = Ui::sending;
      });
  if (!captured) {
    LOG_WARN("Camera recording stopped: {}", camera_capture_.error());
    StopCamera(Ui::local_error);
  } else if (!sent) {
    StopCamera(Ui::connection_error);
  }
}

void GuiRuntime::SendCameraStatus(const std::string& id, CameraControl status) {
  RemoteAction action{};
  action.type = ControlType::camera_status;
  action.camera = status;
  const auto message = action.to_json();
  SendControllerData(id, message.data(), message.size(), kControlStream);
}

void GuiRuntime::HandleCameraRequest(const std::string& id, PeerEventHandler* source,
                                     CameraControl request) {
  if (unattended_host_ || id.empty()) return;
  {
    std::lock_guard lock(incoming_camera_mutex_);
    auto events = ControllerEvents(id);
    if (!events || events.get() != source || !IsAuthorizedController(id)) return;
    if (request.state == CameraState::off) {
      if (incoming_camera_controller_ == id && incoming_camera_request_ == request.request_id) {
        virtual_camera_.Close();
        incoming_camera_controller_.clear();
        incoming_camera_request_ = 0;
        incoming_camera_frame_controller_.clear();
        incoming_camera_frame_request_ = 0;
        incoming_camera_frame_id_ = 0;
        incoming_camera_frame_received_ = 0;
        incoming_camera_jpeg_.clear();
      }
    } else if (!incoming_camera_controller_.empty() && incoming_camera_controller_ != id) {
      request.state = CameraState::busy;
    } else if (request.state != CameraState::ready) {
      request.state = CameraState::unavailable;
    } else if (!virtual_camera_.Open()) {
      LOG_WARN("Cannot open virtual camera: {}", virtual_camera_.error());
      request.state = CameraState::unavailable;
    } else {
      incoming_camera_controller_ = id;
      incoming_camera_request_ = request.request_id;
      incoming_camera_frame_controller_.clear();
      incoming_camera_frame_request_ = 0;
      incoming_camera_frame_id_ = 0;
      incoming_camera_frame_received_ = 0;
      incoming_camera_jpeg_.clear();
    }
  }
  SendCameraStatus(id, request);
}

void GuiRuntime::HandleCameraFrame(const std::string& id, PeerEventHandler* source,
                                   const CameraFrameChunk& chunk) {
  if (id.empty() || chunk.request_id == 0 || chunk.frame_id == 0 ||
      chunk.chunk_count == 0 || chunk.chunk_index >= chunk.chunk_count ||
      chunk.frame_bytes == 0 || chunk.frame_bytes > kMaxCameraFrameBytes ||
      chunk.data.empty() || chunk.data.size() > kMaxCameraFrameChunkBytes)
    return;
  std::lock_guard lock(incoming_camera_mutex_);
  if (incoming_camera_controller_ != id ||
      incoming_camera_request_ != chunk.request_id || !source ||
      ControllerEvents(id).get() != source || !IsAuthorizedController(id) ||
      !virtual_camera_.IsOpen())
    return;
  if (incoming_camera_frame_id_ != chunk.frame_id ||
      incoming_camera_frame_controller_ != id ||
      incoming_camera_frame_request_ != chunk.request_id) {
    incoming_camera_frame_controller_ = id;
    incoming_camera_frame_request_ = chunk.request_id;
    incoming_camera_frame_id_ = chunk.frame_id;
    incoming_camera_frame_bytes_ = chunk.frame_bytes;
    incoming_camera_frame_chunks_ = chunk.chunk_count;
    incoming_camera_frame_received_ = 0;
    incoming_camera_jpeg_.clear();
  } else if (incoming_camera_frame_bytes_ != chunk.frame_bytes ||
             incoming_camera_frame_chunks_ != chunk.chunk_count) {
    return;
  }
  if (chunk.chunk_index != incoming_camera_frame_received_) return;
  if (incoming_camera_jpeg_.size() + chunk.data.size() > chunk.frame_bytes)
    return;
  incoming_camera_jpeg_.insert(incoming_camera_jpeg_.end(), chunk.data.begin(),
                               chunk.data.end());
  ++incoming_camera_frame_received_;
  if (incoming_camera_frame_received_ < incoming_camera_frame_chunks_) return;
  if (incoming_camera_jpeg_.size() != incoming_camera_frame_bytes_) {
    incoming_camera_frame_id_ = 0;
    incoming_camera_frame_received_ = 0;
    incoming_camera_jpeg_.clear();
    return;
  }

  std::vector<uint8_t> jpeg;
  jpeg.swap(incoming_camera_jpeg_);
  incoming_camera_frame_controller_.clear();
  incoming_camera_frame_request_ = 0;
  incoming_camera_frame_id_ = 0;
  incoming_camera_frame_bytes_ = 0;
  incoming_camera_frame_chunks_ = 0;
  incoming_camera_frame_received_ = 0;

  int width = 0, height = 0, channels = 0;
  if (jpeg.size() > kMaxCameraFrameBytes ||
      !stbi_info_from_memory(jpeg.data(), static_cast<int>(jpeg.size()), &width,
                             &height, &channels) ||
      width < 16 || height < 16 || width > 1280 || height > 720 ||
      (width & 1) || (height & 1))
    return;
  int decoded_width = width;
  int decoded_height = height;
  std::unique_ptr<unsigned char, void (*)(void*)> pixels(
      stbi_load_from_memory(jpeg.data(), static_cast<int>(jpeg.size()),
                            &decoded_width, &decoded_height, &channels,
                            STBI_rgb_alpha),
      &stbi_image_free);
  if (!pixels || decoded_width != width || decoded_height != height) return;
  const size_t y_bytes = static_cast<size_t>(width) * height;
  std::vector<uint8_t> nv12(y_bytes * 3 / 2);
  if (libyuv::ABGRToNV12(pixels.get(), width * 4, nv12.data(), width,
                         nv12.data() + y_bytes, width, width, height) != 0)
    return;
  virtual_camera_.Push(nv12.data(), nv12.size(), width, height);
}

void GuiRuntime::ReceiveCameraFrame(const std::string& id, PeerEventHandler* source,
                                    const MiniRtcVideoFrame* frame) {
  if (!frame || id.empty()) return;
  const auto* native = GetNativeCameraFrame(frame);
  const uint32_t width = native ? native->width : frame->width;
  const uint32_t height = native ? native->height : frame->height;
  if (!width || !height || width > 4096 || height > 4096 ||
      (width & 1) || (height & 1))
    return;
  const size_t size = static_cast<size_t>(width) * height * 3 / 2;
  std::lock_guard lock(incoming_camera_mutex_);
  if (incoming_camera_controller_ != id || !source ||
      ControllerEvents(id).get() != source || !IsAuthorizedController(id))
    return;
  const uint8_t* nv12 = nullptr;
  if (native) {
    incoming_camera_nv12_.resize(size);
    if (native->copy_to_nv12(native->owner, incoming_camera_nv12_.data(), size) != 0) return;
    nv12 = incoming_camera_nv12_.data();
  } else {
    if (!frame->data || frame->size < size) return;
    nv12 = reinterpret_cast<const uint8_t*>(frame->data);
  }
#ifdef _WIN32
  if (unattended_host_) {
    // The persistent SYSTEM host owns the RTC session; forward the frame to
    // the user-session frontend that owns the virtual camera device.
    if (size > 900 * 1024 || !local_host_) return;
    uint64_t epoch = 0;
    {
      std::lock_guard state_lock(local_host_state_mutex_);
      const auto found = local_controller_info_.find(id);
      if (local_gui_ready_ && found != local_controller_info_.end() &&
          found->second.contains("epoch"))
        epoch = found->second.at("epoch").get<uint64_t>();
    }
    if (!epoch) return;
    local_host_->Send({{"op", "camera_nv12"}, {"id", id}, {"epoch", epoch},
                       {"request_id", incoming_camera_request_},
                       {"tick", GetTickCount64()}, {"width", width},
                       {"height", height},
                       {"bytes", nlohmann::json::binary(
                           std::vector<uint8_t>(nv12, nv12 + size))}});
    return;
  }
#endif
  virtual_camera_.Push(nv12, size, width, height);
}

void GuiRuntime::ReceiveCameraFrameFromLocalHost(const std::string& id, uint32_t request,
                                                 const uint8_t* nv12, size_t size,
                                                 uint32_t width, uint32_t height) {
  if (id.empty() || !request || !nv12 || !width || !height ||
      width > 4096 || height > 4096 || (width & 1) || (height & 1) ||
      size != static_cast<size_t>(width) * height * 3 / 2)
    return;
  std::lock_guard lock(incoming_camera_mutex_);
  if (incoming_camera_controller_ != id || incoming_camera_request_ != request ||
      !virtual_camera_.IsOpen())
    return;
  virtual_camera_.Push(nv12, size, width, height);
}

void GuiRuntime::ReleaseIncomingCamera(const std::string& id) {
  std::lock_guard lock(incoming_camera_mutex_);
  if (incoming_camera_controller_ != id) return;
  virtual_camera_.Close();
  incoming_camera_controller_.clear();
  incoming_camera_request_ = 0;
  incoming_camera_frame_controller_.clear();
  incoming_camera_frame_request_ = 0;
  incoming_camera_frame_id_ = 0;
  incoming_camera_frame_received_ = 0;
  incoming_camera_jpeg_.clear();
}

}  // namespace crossdesk
