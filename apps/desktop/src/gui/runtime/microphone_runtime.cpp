#include "runtime/gui_runtime.h"

#include <utility>

#include "rd_log.h"

namespace crossdesk {
namespace {

// An Opus packet can decode to at most 120 ms of mono PCM at 48 kHz.
constexpr size_t kMaxDecodedFrameBytes = 48000 * 120 / 1000 * sizeof(int16_t);

int SendMicrophoneRequest(gui_detail::RemoteSession& session, MicrophoneControl request) {
  auto events = session.peer_events_;
  if (!session.peer_ || !events || !events->DataAllowed()) return -1;
  auto lease = events->EnterCallback();
  if (!lease) return -1;
  RemoteAction action{};
  action.type = ControlType::microphone_request;
  action.microphone = request;
  const auto message = action.to_json();
  const auto wire_id = events->WireId(session.remote_id_);
  return PeerSendReliableDataFrameToPeer(session.peer_, message.data(), message.size(),
      kControlStream, wire_id.data(), wire_id.size());
}

}  // namespace

void GuiRuntime::ToggleMicrophone(const std::shared_ptr<RemoteSession>& session) {
  if (microphone_target_ == session) {
    StopMicrophone();
    return;
  }
  if (!session || session->view_only_ || session->closing_ || !session->stream_window_open_ ||
      !session->microphone_supported_ || session->connection_status_ != MiniRtcConnectionConnected)
    return;

  StopMicrophone();
  microphone_target_ = session;
  if (++next_microphone_request_ == 0) ++next_microphone_request_;
  {
    std::lock_guard lock(session->microphone_reply_mutex_);
    session->microphone_request_id_ = next_microphone_request_;
    session->microphone_reply_.reset();
  }
  session->microphone_ui_ = RemoteSession::MicrophoneUi::waiting;
  microphone_reply_deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  if (SendMicrophoneRequest(*session, {next_microphone_request_, MicrophoneState::ready}) != 0)
    StopMicrophone(RemoteSession::MicrophoneUi::connection_error);
}

void GuiRuntime::StopMicrophone(RemoteSession::MicrophoneUi result) {
  const auto session = std::exchange(microphone_target_, {});
  if (!session) return;
  microphone_capture_.Stop();
  microphone_capture_started_ = false;
  session->microphone_ui_ = result;
  uint32_t id;
  {
    std::lock_guard lock(session->microphone_reply_mutex_);
    id = std::exchange(session->microphone_request_id_, 0);
    session->microphone_reply_.reset();
  }
  if (id && !session->closing_ && session->connection_status_ == MiniRtcConnectionConnected)
    SendMicrophoneRequest(*session, {id, MicrophoneState::off});
}

void GuiRuntime::TickMicrophone() {
  const auto session = microphone_target_;
  if (!session) return;
  using Ui = RemoteSession::MicrophoneUi;
  if (!session->microphone_supported_ || !session->stream_window_open_ ||
      session->closing_ || session->connection_status_ != MiniRtcConnectionConnected) {
    StopMicrophone();
    return;
  }

  std::optional<MicrophoneState> reply;
  {
    std::lock_guard lock(session->microphone_reply_mutex_);
    // Disconnection invalidates the request even if the same session has
    // already reconnected by the time this tick runs.
    reply = session->microphone_request_id_ == 0 ? MicrophoneState::off
             : std::exchange(session->microphone_reply_, std::nullopt);
  }
  if (reply && *reply != MicrophoneState::ready) {
    StopMicrophone(*reply == MicrophoneState::busy ? Ui::busy :
                   *reply == MicrophoneState::unavailable ? Ui::remote_error : Ui::off);
    return;
  }
  if (!microphone_capture_started_) {
    if (!reply) {
      if (std::chrono::steady_clock::now() >= microphone_reply_deadline_)
        StopMicrophone(Ui::connection_error);
      return;
    }
    if (!microphone_capture_.Start()) {
      LOG_WARN("Cannot start microphone recording: {}", microphone_capture_.error());
      StopMicrophone(Ui::local_error);
      return;
    }
    microphone_capture_started_ = true;
  }

  const auto events = session->peer_events_;
  if (!events || !events->DataAllowed() || !session->peer_) {
    StopMicrophone();
    return;
  }
  auto lease = events->EnterCallback();
  if (!lease) {
    StopMicrophone();
    return;
  }
  const auto wire_id = events->WireId(session->remote_id_);
  bool sent = true;
  const bool captured = microphone_capture_.Drain([&](const char* samples, size_t size) {
    if (!sent) return;
    MiniRtcAudioFrame frame{};
    frame.data = samples;
    frame.size = size;
    frame.captured_timestamp = MiniRtcGetSystemTimeMicros(session->peer_);
    sent = PeerSendAudioFrameToPeer(session->peer_, &frame, kMicrophoneStream,
                                    wire_id.data(), wire_id.size()) == 0;
    if (sent) session->microphone_ui_ = Ui::sending;
  });
  if (!captured) {
    LOG_WARN("Microphone recording stopped: {}", microphone_capture_.error());
    StopMicrophone(Ui::local_error);
  } else if (!sent) {
    StopMicrophone(Ui::connection_error);
  }
}

void GuiRuntime::SendMicrophoneStatus(const std::string& id, MicrophoneControl status) {
  RemoteAction action{};
  action.type = ControlType::microphone_status;
  action.microphone = status;
  const auto message = action.to_json();
  SendControllerData(id, message.data(), message.size(), kControlStream);
}

void GuiRuntime::HandleMicrophoneRequest(const std::string& id, PeerEventHandler* source,
                                         MicrophoneControl request) {
  if (unattended_host_ || id.empty()) return;
  {
    std::lock_guard lock(incoming_microphone_mutex_);
    if (ControllerEvents(id).get() != source || !IsAuthorizedController(id)) return;
    if (request.state == MicrophoneState::off) {
      if (incoming_microphone_controller_ == id && incoming_microphone_request_ == request.request_id) {
        virtual_microphone_.Close();
        incoming_microphone_controller_.clear();
        incoming_microphone_request_ = 0;
      }
    } else if (!incoming_microphone_controller_.empty() && incoming_microphone_controller_ != id) {
      request.state = MicrophoneState::busy;
    } else if (virtual_microphone_.Open()) {
      incoming_microphone_controller_ = id;
      incoming_microphone_request_ = request.request_id;
    } else {
      request.state = MicrophoneState::unavailable;
    }
  }
  SendMicrophoneStatus(id, request);
}

void GuiRuntime::ReceiveMicrophoneAudio(const std::string& id, PeerEventHandler* source,
                                        const char* data, size_t size, uint32_t ipc_request) {
  if (id.empty() || !data || !size || size > kMaxDecodedFrameBytes || size % sizeof(int16_t)) return;
  uint32_t failed_request;
  {
    std::lock_guard lock(incoming_microphone_mutex_);
    if (incoming_microphone_controller_ != id ||
        (ipc_request && ipc_request != incoming_microphone_request_) ||
        ControllerEvents(id).get() != source ||
        !IsAuthorizedController(id)) return;
#ifdef _WIN32
    if (unattended_host_) {
      // Only the attached interactive frontend can open the user's audio endpoint.
      std::lock_guard state_lock(local_host_state_mutex_);
      const auto found = local_controller_info_.find(id);
      if (local_gui_ready_ && local_host_ && found != local_controller_info_.end() &&
          found->second.contains("epoch")) {
        local_host_->Send({{"op", "microphone_pcm"}, {"id", id}, {"epoch", found->second.at("epoch")},
            {"request_id", incoming_microphone_request_}, {"tick", GetTickCount64()},
            {"bytes", nlohmann::json::binary(std::vector<uint8_t>(data, data + size))}});
      }
      return;
    }
#endif
    if (virtual_microphone_.Push(data, size)) return;
    virtual_microphone_.Close();
    failed_request = std::exchange(incoming_microphone_request_, 0);
    incoming_microphone_controller_.clear();
  }
  SendMicrophoneStatus(id, {failed_request, MicrophoneState::unavailable});
}

void GuiRuntime::ReleaseIncomingMicrophone(const std::string& id) {
  std::lock_guard lock(incoming_microphone_mutex_);
  if (incoming_microphone_controller_ != id) return;
  virtual_microphone_.Close();
  incoming_microphone_controller_.clear();
  incoming_microphone_request_ = 0;
}

void GuiRuntime::HandleMicrophoneDeviceRemoved(uint32_t device) {
  std::string id;
  uint32_t request;
  {
    std::lock_guard lock(incoming_microphone_mutex_);
    if (!virtual_microphone_.DeviceRemoved(device)) return;
    id.swap(incoming_microphone_controller_);
    request = std::exchange(incoming_microphone_request_, 0);
  }
  if (request) SendMicrophoneStatus(id, {request, MicrophoneState::unavailable});
}

}  // namespace crossdesk
