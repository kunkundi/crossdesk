#include "runtime/gui_runtime.h"

#include "rd_log.h"
#include "web_clipboard_protocol.h"

namespace crossdesk {
using Json = nlohmann::json;

// These are the only outbound signals a media endpoint may submit through
// the device's authenticated socket. Device login/settings stay with the host.
std::string GuiRuntime::SignalRecipient(const Json& signal, const std::string& device) {
  if (!signal.is_object() || signal.value("transmission_id", "") != device) return {};
  const auto type = signal.value("type", "");
  if ((type == "offer" || type == "video_update" || type == "new_candidate" ||
       type == "new_candidate_mid" ||
       type == "disconnect_peer") &&
      signal.value("user_id", "") == device)
    return signal.value("remote_user_id", "");
  return {};
}

static bool IsSessionSignal(const std::string& type) {
  return type == "answer" || type == "video_update" || type == "new_candidate" ||
         type == "new_candidate_mid";
}

void GuiRuntime::AnnounceEndpoint() {
  if (unattended_host_ && local_host_) id_router_.Announce();
}

void GuiRuntime::ResetEndpointRoutes() {
  if (unattended_host_) {
    id_router_.DetachGui(false);
    return;
  }
  {
    std::lock_guard lock(endpoint_mutex_);
    endpoint_routes_.clear();
    endpoint_attachment_ = endpoint_pipe_generation_ = 0;
    ready_endpoint_device_.clear();
    has_endpoint_routes_ = false;
  }
  ResetEndpointPeers();
}

void GuiRuntime::RetireEndpointPeer(const std::string& id, bool aborted) {
  const auto it = endpoint_peers_.find(id);
  if (it == endpoint_peers_.end()) return;
  auto events = it->second;
  // Drain workers before cleaning up ID-keyed application state or publishing
  // the next generation. Late callbacks still reference this closed gate.
  events->Deactivate();
  if (events->endpoint_started_) {
    events->ProcessConnectionStatus(MiniRtcConnectionClosed, id, 0, MiniRtcIceFailureUnknown);
    EndpointClosed(id, events->endpoint_epoch_, aborted);
  }
  {
    std::unique_lock lock(remote_sessions_mutex_);
    endpoint_peers_.erase(it);
  }
  auto* peer = events->BoundPeer(nullptr);
  if (peer) {
    UnbindLocalPeer(peer);
    MiniRtcDestroyPeer(&peer);
  }
}

void GuiRuntime::ResetEndpointPeers() {
  if (unattended_host_) id_router_.Reset();
  while (!endpoint_peers_.empty()) {
    const auto id = endpoint_peers_.begin()->first;
    RetireEndpointPeer(id);
  }
}

bool GuiRuntime::CreateEndpointPeer(const std::string& id, uint64_t epoch, const std::string& device) {
  auto events = std::make_shared<PeerEventHandler>(*this, unattended_host_ ? nullptr : thumbnail_);
  events->endpoint_id_ = id;
  events->endpoint_device_ = device;
  events->endpoint_epoch_ = epoch;
  auto params = params_;
  params.user_id = events->endpoint_device_.c_str();
  params.user_data = events.get();
  params.on_signal_exchange = nullptr;
  params.on_signal_message = nullptr;
  params.on_signal_status = nullptr;
  auto* media = config_center_->CreateIdPeer(&params, dll_log_path_.c_str(), preferred_video_codec_);
  if (!media) return false;
  events->BindPeer(media);
  {
    std::unique_lock lock(remote_sessions_mutex_);
    endpoint_peers_.emplace(id, events);
  }
  RegisterStreams(media, std::max<size_t>(1, devices_.DisplayStreamCount()));
  MiniRtcAddDataStream(media, web_clipboard::kStream, true);
  if (managed_host_frontend_) {
    BindLocalPeer(media, {}, {}, [this, epoch](const std::string& remote, bool audio, size_t bytes) {
      CountEndpointPayload(remote, epoch, true, audio, bytes);
    });
  }
  const MiniRtcSignalingTransport transport{sizeof(MiniRtcSignalingTransport), device.c_str(),
                                           SendEndpointSignal, events.get()};
  if (MiniRtcInitWithSignaling(media, &transport) != 0) {
    RetireEndpointPeer(id);
    return false;
  }
  return true;
}

void GuiRuntime::DeliverEndpointInput(EndpointInput input) {
  const auto& id = input.id;
  if (input.type == MiniRtcSessionStart) {
    auto current = endpoint_peers_.find(id);
    if (current == endpoint_peers_.end() || current->second->endpoint_epoch_ != input.epoch) {
      RetireEndpointPeer(id);
      if (!CreateEndpointPeer(id, input.epoch, input.device)) {
        EndpointClosed(id, input.epoch, true);
        return;
      }
    }
    auto& events = endpoint_peers_.at(id);
    if (events->endpoint_started_) return;
    events->endpoint_started_ = true;
    auto observe = [](MiniRtcSessionEvent event, void* context) {
      auto* events = static_cast<PeerEventHandler*>(context);
      auto lease = events->EnterCallback();
      if (!lease) return;
      auto& owner = events->owner_;
      const auto& id = events->endpoint_id_;
      const auto epoch = events->endpoint_epoch_;
      if (owner.unattended_host_) {
        owner.id_router_.ObserveHost(id, epoch, event);
        return;
      }
      std::lock_guard lock(owner.endpoint_mutex_);
      const auto it = owner.endpoint_routes_.find(id);
      if (it == owner.endpoint_routes_.end() || it->second.epoch != epoch ||
          it->second.state != EndpointState::Active)
        return;
      if (!owner.local_host_->Send({{"op", "rtc_state"},
                                    {"attachment", owner.endpoint_attachment_},
                                    {"id", id},
                                    {"epoch", epoch},
                                    {"event", static_cast<int>(event)}},
                                   owner.endpoint_pipe_generation_) &&
          owner.local_host_->Generation() == owner.endpoint_pipe_generation_)
        owner.local_host_->Reconnect();
    };
    if (MiniRtcStartIncomingSession(events->BoundPeer(nullptr), id.c_str(), input.data.data(),
                                    input.data.size(), observe, events.get()) != 0)
      RetireEndpointPeer(id, true);
    return;
  }
  const auto it = endpoint_peers_.find(id);
  if (it == endpoint_peers_.end() || it->second->endpoint_epoch_ != input.epoch) return;
  if (input.type == MiniRtcSessionEnd) {
    if (MiniRtcSetSignalingStatus(it->second->BoundPeer(nullptr), MiniRtcSignalClosed) != 0)
      LOG_WARN("Failed to close endpoint signaling for [{}]", id);
    RetireEndpointPeer(id);
    return;
  }
  if (MiniRtcReceiveSignalingMessage(it->second->BoundPeer(nullptr), input.data.data(),
                                     input.data.size()) != 0)
    RetireEndpointPeer(id, true);
}

void GuiRuntime::TickEndpointPeers() {
  for (auto& event : id_router_.TakeEvents()) {
    if (std::holds_alternative<std::monostate>(event)) {
      while (!endpoint_peers_.empty()) {
        const auto id = endpoint_peers_.begin()->first;
        RetireEndpointPeer(id);
      }
      continue;
    }
    auto& input = std::get<EndpointInput>(event);
    if (!id_router_.OwnsHost(input.id, input.epoch)) continue;
    DeliverEndpointInput(std::move(input));
  }
  for (auto it = endpoint_peers_.begin(); it != endpoint_peers_.end();) {
    auto current = it++;
    if (current->second->endpoint_closed_) {
      const auto id = current->first;
      RetireEndpointPeer(id);
    }
  }
}

void GuiRuntime::UpdateEndpointReadiness() {
  if (!managed_host_frontend_ || !endpoint_transport_configured_ || !peer_ || !signal_connected_) return;
  uint64_t attachment;
  {
    std::lock_guard lock(endpoint_mutex_);
    attachment = endpoint_attachment_;
    if (!attachment || !ready_endpoint_device_.empty()) return;
  }
  if (!IdConnectionsAllowed() || !local_host_->Connected() || local_host_status_.config_dirty ||
      local_host_status_.identity_dirty || local_host_status_.trusted_dirty ||
      !config_center_->HasValidSignalingProxy()) return;
  const auto identity = settings_.ActiveIdentity();
  const auto device = identity.substr(0, identity.find('@'));
  if (device.empty()) return;
  if (initialized_endpoint_device_.empty()) {
    if (devices_.EnsureCaptureReady() != 0) return;
    initialized_endpoint_device_ = device;
  }
  if (initialized_endpoint_device_ != device) {
    if (!HasActiveSession()) CloseConnectionPeer();
    return;
  }
  std::lock_guard lock(endpoint_mutex_);
  if (endpoint_attachment_ == attachment &&
      local_host_->Send({{"op", "rtc_ready"}, {"attachment", attachment}, {"device", device}}))
    ready_endpoint_device_ = device;
}

int GuiRuntime::SendEndpointSignal(const char* wire, size_t size, void* context) {
  auto& events = *static_cast<PeerEventHandler*>(context);
  auto callback = events.EnterCallback();
  if (!callback) return -1;
  auto& owner = events.owner_;
  const auto signal = Json::parse(wire, wire + size, nullptr, false);
  if (SignalRecipient(signal, events.endpoint_device_) != events.endpoint_id_) return -1;
  if (owner.unattended_host_)
    return owner.id_router_.SendHost(events.endpoint_id_, events.endpoint_epoch_, wire, size);
  std::lock_guard lock(owner.endpoint_mutex_);
  const auto it = owner.endpoint_routes_.find(events.endpoint_id_);
  if (it == owner.endpoint_routes_.end() || it->second.epoch != events.endpoint_epoch_ ||
      it->second.state != EndpointState::Active) return -1;
  const Json frame{{"op", "rtc_output"}, {"id", events.endpoint_id_}, {"epoch", events.endpoint_epoch_},
                   {"attachment", owner.endpoint_attachment_}, {"signal", signal}};
  if (owner.local_host_->Send(frame, owner.endpoint_pipe_generation_)) return 0;
  if (signal.value("type", "") == "offer" &&
      owner.local_host_->Generation() == owner.endpoint_pipe_generation_) owner.local_host_->Reconnect();
  return -1;
}

void GuiRuntime::CountEndpointPayload(const std::string& id, uint64_t epoch, bool tx, bool audio, size_t bytes) {
  if (!has_endpoint_routes_) return;
  std::lock_guard lock(endpoint_mutex_);
  auto it = endpoint_routes_.find(id);
  if (it == endpoint_routes_.end() || it->second.epoch != epoch ||
      it->second.state != EndpointState::Active) return;
  auto& route = it->second;
  if (audio)
    (tx ? route.audio_tx : route.audio_rx) += bytes;
  else
    (tx ? route.file_tx : route.file_rx) += bytes;
}

void GuiRuntime::EndpointClosed(const std::string& id, uint64_t epoch, bool aborted) {
  if (unattended_host_) {
    id_router_.CloseHost(id, epoch, aborted);
    return;
  }
  std::lock_guard lock(endpoint_mutex_);
  const auto it = endpoint_routes_.find(id);
  if (it == endpoint_routes_.end() || it->second.epoch != epoch) return;
  const Json end{{"op", "rtc_end"}, {"id", id}, {"epoch", epoch},
                 {"attachment", endpoint_attachment_}, {"aborted", aborted}};
  if (!local_host_->Send(end, endpoint_pipe_generation_) &&
      local_host_->Generation() == endpoint_pipe_generation_) local_host_->Reconnect();
  local_host_->ReportPayload(id, it->second.epoch, "gui");
  const auto& route = it->second;
  LOG_INFO("RTC session ended owner=gui epoch={} audio_tx={} audio_rx={} file_tx={} file_rx={}",
           route.epoch, route.audio_tx, route.audio_rx, route.file_tx, route.file_rx);
  endpoint_routes_.erase(it);
  has_endpoint_routes_ = !endpoint_routes_.empty();
}

bool GuiRuntime::HandleEndpointMessage(const Json& message) {
  const auto op = message.value("op", "");
  if (!op.starts_with("rtc_")) return false;
  const auto attachment = message.value("attachment", uint64_t{0});
  if (!attachment || !HasRegistration()) return true;
  if (unattended_host_) {
    id_router_.HandleGui(message);
    return true;
  }
  std::unique_lock lock(endpoint_mutex_);
  if (op == "rtc_available" && managed_host_frontend_) {
    if (local_host_->Generation() == endpoint_pipe_generation_ && attachment < endpoint_attachment_)
      return true;
    if (attachment != endpoint_attachment_) {
      lock.unlock();
      ResetEndpointRoutes();
      lock.lock();
      endpoint_attachment_ = attachment;
    }
    endpoint_pipe_generation_ = local_host_->Generation();
    local_host_->EnableDataPipe(message.at("data_attachment"));
    return true;
  }
  if (attachment != endpoint_attachment_ || endpoint_pipe_generation_ != local_host_->Generation())
    return true;
  if (op == "rtc_reset") {
    lock.unlock();
    ResetEndpointRoutes();
    return true;
  }
  const auto id = message.value("id", "");
  const auto epoch = message.value("epoch", uint64_t{0});
  if (id.empty() || id.size() > 128 || !epoch) return true;
  if (op == "rtc_prepare" && managed_host_frontend_) {
    const auto reply = [&](const char* op) {
      local_host_->Send({{"op", op}, {"attachment", attachment}, {"id", id}, {"epoch", epoch}},
                        endpoint_pipe_generation_);
      return true;
    };
    if (ready_endpoint_device_.empty() || !IdConnectionsAllowed()) return reply("rtc_abort");
    {
      std::lock_guard mirrors(local_host_state_mutex_);
      if (mirrored_controllers_.contains(id)) return reply("rtc_abort");
    }
    auto [it, inserted] = endpoint_routes_.try_emplace(
        id, EndpointRoute{epoch, EndpointState::Prepared, ready_endpoint_device_});
    // A cancelled prepare may never have got its abort before reconnection.
    if (!inserted && it->second.state != EndpointState::Active && it->second.epoch < epoch)
      it->second.epoch = epoch;
    if (it->second.epoch != epoch) return true;
    const auto device = it->second.device;
    lock.unlock();
    const auto existing = endpoint_peers_.find(id);
    if (existing == endpoint_peers_.end() || existing->second->endpoint_epoch_ != epoch) {
      RetireEndpointPeer(id);
      if (!CreateEndpointPeer(id, epoch, device)) {
        std::lock_guard guard(endpoint_mutex_);
        endpoint_routes_.erase(id);
        return reply("rtc_abort");
      }
    }
    return reply("rtc_prepared");
  }
  auto it = endpoint_routes_.find(id);
  // A password-authorized rejoin can race the previous transport's terminal
  // callback. Fence its late rtc_end without allocating a second owner.
  if (op == "rtc_input" && managed_host_frontend_ && message.contains("previous_epoch") &&
      message.at("signal").value("type", "") == "start" &&
      !ready_endpoint_device_.empty()) {
    const auto previous = message.at("previous_epoch").get<uint64_t>();
    const auto& join = message.at("signal");
    if (epoch <= previous || join.value("remote_user_id", "") != id || !join.contains("ice") ||
        join.value("transmission_id", "") != ready_endpoint_device_ ||
        (it != endpoint_routes_.end() && it->second.epoch != previous)) return true;
    // Report the retired generation's totals and drain its callbacks while
    // its own route is still visible. The host has already committed epoch.
    lock.unlock();
    RetireEndpointPeer(id);
    lock.lock();
    it = endpoint_routes_
             .insert_or_assign(id, EndpointRoute{epoch, EndpointState::Prepared, ready_endpoint_device_})
             .first;
  }
  if (it == endpoint_routes_.end() || it->second.epoch != epoch) return true;
  if (op == "rtc_abort" && managed_host_frontend_ && it->second.state != EndpointState::Active) {
    endpoint_routes_.erase(it);
    lock.unlock();
    RetireEndpointPeer(id);
  } else if (op == "rtc_input" && managed_host_frontend_) {
    const auto& signal = message.at("signal");
    const auto type = signal.value("type", "");
    const bool join = type == "start";
    if (join && !signal.contains("ice")) return true;
    if (!join && type != "end" && !IsSessionSignal(type)) return true;
    if (signal.value("remote_user_id", "") != id ||
        signal.value("transmission_id", "") != it->second.device ||
        (!join && it->second.state != EndpointState::Active))
      return true;
    it->second.state = EndpointState::Active;
    has_endpoint_routes_ = true;
    auto device = it->second.device;
    lock.unlock();
    if (join)
      DeliverEndpointInput({id, epoch, MiniRtcSessionStart, std::move(device), signal.at("ice").dump()});
    else if (type == "end")
      DeliverEndpointInput({id, epoch, MiniRtcSessionEnd, std::move(device), {}});
    else
      DeliverEndpointInput({id, epoch, MiniRtcSessionMessage, std::move(device), signal.dump()});
  }
  return true;
}
}  // namespace crossdesk
