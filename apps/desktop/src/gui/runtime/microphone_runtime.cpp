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
  if (!session) return;
  session->microphone_restore_pending_ = false;
  if (microphone_target_ == session) {
    StopMicrophone();
    SaveToolbarPreference(*session, &ToolbarPreferences::microphone, false);
    return;
  }
  if (session->view_only_ || session->closing_ || !session->stream_window_open_ ||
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
  {
    std::lock_guard lock(session->remote_version_mutex_);
    // Windows can be waiting for first-use driver installation and UAC.
    auto timeout = session->remote_platform_ == HostPlatform::Windows
        ? std::chrono::seconds(150) : std::chrono::seconds(5);
    microphone_reply_deadline_ = std::chrono::steady_clock::now() + timeout;
  }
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

#ifdef _WIN32
void GuiRuntime::RefreshVbCableEndpoint() {
  std::lock_guard lock(incoming_microphone_mutex_);
  if (vb_cable_job_.valid()) return;
  if (VbCableRestartPending()) vb_cable_state_ = VbCableSetup::restart_required;
  else if (VirtualMicrophone::HasCableEndpoint()) vb_cable_state_ = VbCableSetup::ready;
  else if (vb_cable_state_ == VbCableSetup::ready) vb_cable_state_ = VbCableSetup::idle;
}

void GuiRuntime::StartVbCableSetupLocked() {
  if (vb_cable_job_.valid()) return;
  vb_cable_job_ = std::async(std::launch::async, PrepareVbCable);
  vb_cable_state_ = VbCableSetup::installing;
}

void GuiRuntime::PollVbCableSetup() {
  if (vb_cable_state_ != VbCableSetup::installing) return;
  std::string id;
  MicrophoneControl reply{};
  {
    std::lock_guard lock(incoming_microphone_mutex_);
    if (!vb_cable_job_.valid() ||
        vb_cable_job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    vb_cable_state_ = vb_cable_job_.get();
    auto pending = std::exchange(pending_microphone_, std::nullopt);
    if (!pending) return;
    auto source = pending->source.lock();
    id = pending->controller;
    if (!source || ControllerEvents(id) != source || !IsAuthorizedController(id)) return;
    reply = {pending->request, MicrophoneState::unavailable};
    if (vb_cable_state_ == VbCableSetup::ready && virtual_microphone_.Open(reply.request_id)) {
      incoming_microphone_controller_ = id;
      incoming_microphone_request_ = reply.request_id;
      reply.state = MicrophoneState::ready;
    }
  }
  SendMicrophoneStatus(id, reply);
}
#endif

MicrophoneInputStatus GuiRuntime::UpdateMicrophoneDefaults() {
  // The outgoing capture follows the system default. Never redirect it into
  // our incoming stream (self-connect or a second, simultaneous session).
  const bool enabled = !stopping_ && !microphone_target_ && config_center_ &&
                       config_center_->AutoSwitchMicrophoneInput();
#if defined(_WIN32) || defined(__APPLE__)
  return session_microphone_defaults_.SetSharing(
      enabled ? virtual_microphone_.ReceivingGeneration() : 0);
#elif defined(__linux__) && !defined(__OHOS__)
  return virtual_microphone_.UpdateDefaultInput(enabled);
#else
  return MicrophoneInputStatus::ready;
#endif
}

void GuiRuntime::TickMicrophone() {
#ifdef _WIN32
  PollVbCableSetup();
#endif
  // Host-only sessions have no microphone_target_.
  const auto input = UpdateMicrophoneDefaults();
  if (input == MicrophoneInputStatus::disconnected) HandleMicrophoneDeviceRemoved(0);
  microphone_input_failed_ = input == MicrophoneInputStatus::failed;
  const auto session = microphone_target_;
  if (!session) return;
  using Ui = RemoteSession::MicrophoneUi;
  if (!session->microphone_supported_ || session->view_only_ || !session->stream_window_open_ ||
      session->closing_ || session->connection_status_ != MiniRtcConnectionConnected) {
    StopMicrophone();
    return;
  }

  if (!microphone_capture_started_) {
    // Keep the ready reply until restoration or device cleanup finishes.
    if (input == MicrophoneInputStatus::pending || input == MicrophoneInputStatus::disconnected) {
      if (std::chrono::steady_clock::now() >= microphone_reply_deadline_)
        StopMicrophone(Ui::local_error);
      return;
    }
    // A failed restore can feed incoming audio back into the outgoing
    // session. Once the incoming stream ends it must not block recording.
    if (input == MicrophoneInputStatus::failed && virtual_microphone_.ReceivingGeneration()) {
      StopMicrophone(Ui::local_error);
      return;
    }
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
  const bool was_sending = session->microphone_ui_ == Ui::sending;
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
  if (!was_sending && session->microphone_ui_ == Ui::sending)
    SaveToolbarPreference(*session, &ToolbarPreferences::microphone, true);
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
    auto events = ControllerEvents(id);
    if (!events || events.get() != source || !IsAuthorizedController(id)) return;
    if (request.state == MicrophoneState::off) {
#ifdef _WIN32
      if (pending_microphone_ && pending_microphone_->controller == id &&
          pending_microphone_->request == request.request_id) pending_microphone_.reset();
#endif
      if (incoming_microphone_controller_ == id && incoming_microphone_request_ == request.request_id) {
        virtual_microphone_.Close();
        incoming_microphone_controller_.clear();
        incoming_microphone_request_ = 0;
      }
#ifdef _WIN32
    } else if (pending_microphone_) {
      if (pending_microphone_->controller == id) {
        pending_microphone_ = PendingMicrophone{id, request.request_id, events};
        return;
      }
      request.state = MicrophoneState::busy;
#endif
    } else if (!incoming_microphone_controller_.empty() && incoming_microphone_controller_ != id) {
      request.state = MicrophoneState::busy;
#ifdef _WIN32
    } else if (vb_cable_state_ == VbCableSetup::installing || VbCableRestartPending()) {
      if (vb_cable_state_ == VbCableSetup::installing) {
        pending_microphone_ = PendingMicrophone{id, request.request_id, events};
        return;
      }
      request.state = MicrophoneState::unavailable;
#endif
    } else if (virtual_microphone_.Open(request.request_id)) {
      incoming_microphone_controller_ = id;
      incoming_microphone_request_ = request.request_id;
#ifdef _WIN32
    } else if (!VirtualMicrophone::HasCableEndpoint() &&
               vb_cable_state_ != VbCableSetup::failed && vb_cable_state_ != VbCableSetup::check_device) {
      StartVbCableSetupLocked();
      pending_microphone_ = PendingMicrophone{id, request.request_id, events};
      return;
#endif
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
#ifdef _WIN32
  if (pending_microphone_ && pending_microphone_->controller == id) pending_microphone_.reset();
#endif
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
