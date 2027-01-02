#include "runtime/peer_event_handler.h"

#include <remote_action.h>
#include <remote_action_json.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "device_controller.h"
#include "drop_directory.h"
#include "file_transfer.h"
#include "localization.h"
#include "platform.h"
#include "platform/video_renderer.h"
#include "rd_log.h"
#include "rendering/video_frame_diagnostics.h"
#include "runtime/gui_runtime.h"
#include "runtime/privacy_session_policy.h"
#include "screen_capturer.h"
#if defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/headless/headless_console.h"
#include "platform/linux/x11_session.h"
#endif

#if _WIN32
#include "interactive_state.h"
#include "service_host.h"
#endif

namespace crossdesk {

HostPlatform GuiRuntime::ClientPlatform() {
#if defined(_WIN32)
  return HostPlatform::Windows;
#elif defined(__APPLE__)
  return HostPlatform::MacOS;
#elif defined(__OHOS__)
  return HostPlatform::HarmonyOS;
#elif defined(__linux__)
  return HostPlatform::Linux;
#else
  return HostPlatform::Unknown;
#endif
}

std::string PeerEventHandler::ConnectionKey(const char* id, size_t size) const {
  if (auto session = direct_.lock()) return session->key;
  return direct_bound_ ? std::string{} : std::string(id, size);
}

std::string PeerEventHandler::WireId(const std::string& key) const {
  if (auto session = direct_.lock()) return session->remote_id;
  return key;
}

std::string PeerEventHandler::HistoryControllerId(const std::string& remote_id) const {
  if (IsDirect()) {
    const auto session = direct_.lock();
    if (!session || !session->channel || !lan::IsIpAddress(session->channel->remote_address)) return {};
    return lan::NormalizeAddress(session->channel->remote_address);
  }
  return Thumbnail::IncomingCloudControllerId(remote_id);
}

void PeerEventHandler::RecordIncomingConnection(const std::string& remote_id, int64_t connected_at) {
  if (!incoming_history_) return;
  auto& history = owner_.controller_history_[remote_id];
  if (history.store) return;  // Already admitted, including a resumed Windows mirror.
  auto& record = history.record;
  record.controller_id = HistoryControllerId(remote_id);
  record.incoming_lan = IsDirect();
  record.remote_id = Thumbnail::IncomingRecordId(record.controller_id, record.incoming_lan);
  if (record.remote_id.empty()) return;
  record.connected_at = connected_at;
  history.store = incoming_history_;
  history.generation = history.store->ClaimRecordGeneration(record.remote_id);
  owner_.QueueIncomingHistory(history);
}

std::string PeerEventHandler::FileTransferDevice(const std::string& remote) const {
  if (!IsDirect()) {
    // A cloud controller gets a new @ suffix on each admission.
    return nlohmann::json::array({"signal", owner_.config_center_->GetSignalServerHost(),
        owner_.config_center_->GetSignalServerPort(), remote.substr(0, remote.find('@'))}).dump();
  }
  const auto session = direct_.lock();
  if (!session || !session->channel) return {};
  // Never key a cached transfer by the random per-connection LAN route.
  if (session->incoming) return HistoryControllerId(remote);
  return session->channel->peer_fingerprint;
}

std::string PeerEventHandler::UnlockChannelBinding() const {
  const auto session = direct_.lock();
  return session && session->channel ? session->channel->unlock_channel_binding : std::string{};
}

bool PeerEventHandler::DataAllowed() const {
  if (!direct_bound_) return !owner_.config_center_->IsIpDirectOnly();
  auto session = direct_.lock();
  return session && session->DataAllowed();
}

void PeerEventHandler::SendClientInfo(MiniRtcPeerPtr* viewer) {
  const nlohmann::json message = {{"type", "client_info"},
                                  {"version", CROSSDESK_VERSION},
                                  {"platform", HostPlatformName(GuiRuntime::ClientPlatform())}};
  const std::string payload = message.dump();
  const int sent = viewer ? PeerSendSignalMessage(viewer, payload.data(), payload.size())
                          : owner_.SendRegistrationMessage(payload.data(), payload.size());
  if (sent != 0) {
    LOG_WARN("Failed to report client information");
  }
}

PeerEventHandler::PeerEventHandler(GuiRuntime& owner, std::shared_ptr<Thumbnail> incoming_history)
    : owner_(owner), incoming_history_(std::move(incoming_history)) {
  owner_.transfers_.Connected(this, "");
}

bool PeerEventHandler::CurrentRegistration() const {
  return !registration_generation_ ||
      (registration_generation_ == owner_.registration_generation_ &&
       server_key_ == owner_.config_center_->ActiveServer().Key());
}

int PeerEventHandler::OnSignalExchange(MiniRtcSignalExchangeStage stage, const char* message,
    size_t size, char* response, size_t capacity, void* user_data) {
  auto* handler = static_cast<PeerEventHandler*>(user_data);
  if (!handler || !message) return -1;
  auto callback = handler->EnterCallback();
  if (!callback || !handler->CurrentRegistration() || handler->owner_.config_center_->IsIpDirectOnly()) return -1;
  const bool login = stage == MiniRtcSignalExchangeStagePrepareLogin || handler->device_login_.Pending();
  if (!login) return 0;
  const auto signal = nlohmann::json::parse(message, message + size, nullptr, false);
  if (!signal.is_object()) return -1;
  try {
    return handler->device_login_.Exchange(
        stage, signal, handler->owner_.trusted_devices_.get(), response, capacity,
        handler->viewer_target_.empty() && handler->owner_.power_endpoint_);
  } catch (const std::exception&) {
    LOG_ERROR("Device login protocol or identity unavailable");
    return -1;
  }
}

void GuiRuntime::ReceiveCloudInvite(const nlohmann::json& message) {
  auto& state = cloud_invite_;
  std::lock_guard lock(state.mutex);
  if (message.value("user_id", "") != state.device) return;
  const auto action = message.value("action", "");
  const auto id = message.value("invite_id", "");
  if (action == "usage") {
    const auto uses = message.find("remaining_uses");
    if (!id.empty() && id == state.active.id && uses != message.end() &&
        uses->is_number_integer() && *uses > 0 && *uses < state.active.remaining_uses)
      state.active.remaining_uses = uses->get<int>();
    return;
  }
  if (action == "used") {
    if (id == state.active.id) state.active = {};
    return;
  }
  if (state.request.empty() || action != state.action ||
      message.value("request_id", "") != state.request) return;
  state.request.clear();
  if (message.value("status", "") != "success") {
    state.error = action != "status";
    return;
  }
  if (action != "issue" && id.empty()) {
    state.active = {};
    return;
  }
  const auto mode = message.value("mode", "");
  const bool reusable = mode == "timed" || mode == "five" || mode == "ten";
  const auto remaining = message.find("expires_in");
  const bool valid_time = remaining != message.end() && remaining->is_number_integer() &&
      *remaining > 0 && *remaining <= TemporaryPassword::max_minutes * 60;
  const int seconds = valid_time ? remaining->get<int>() : 0;
  std::string code;
  if (action == "issue")
    code = TemporaryPassword::Normalize(message.value("code", ""));
  else if (id == state.active.id)
    code = state.active.code;
  int uses = mode == "once" ? 1 : TemporaryPassword::unlimited;
  if (mode == "limited") {
    const auto count = message.find("remaining_uses");
    uses = count != message.end() && count->is_number_integer() &&
           *count >= 1 && *count <= TemporaryPassword::max_uses ? count->get<int>() : 0;
  }
  if (id.empty() || id.size() > 128 || !valid_time || !TemporaryPassword::ValidUses(uses) ||
      (!reusable && mode != "once" && mode != "limited") ||
      (action == "issue" && code.empty())) {
    state.active = {};
    state.error = action == "issue";
    return;
  }
  const auto ttl = std::chrono::seconds(seconds);
  state.active = {id, std::move(code), state.sent + ttl, state.wall_sent + ttl, uses};
  state.confirmed = true;
}

void PeerEventHandler::OnSignalMessage(const char* message, size_t size,
                                       void* user_data) {
  auto* handler = static_cast<PeerEventHandler*>(user_data);
  if (!handler) return;
  auto callback = handler->EnterCallback();
  if (!callback || !handler->CurrentRegistration()) return;
  GuiRuntime* runtime = &handler->owner_;
  if (runtime->config_center_->IsIpDirectOnly() || !message || size == 0) {
    return;
  }
  std::string s(message, size);
  auto j = nlohmann::json::parse(s, nullptr, false);
  if (j.is_discarded() || !j.contains("type") || !j["type"].is_string()) {
    return;
  }
  std::string type = j["type"].get<std::string>();
#ifdef _WIN32
  if (!handler->presence_id_.empty() &&
      ((type != "presence" && type != "presence_update") || j.contains("probe_id") ||
       j.contains("power_v") || !handler->presence_connected_)) return;
  if (runtime->unattended_host_ && runtime->local_host_ &&
      (type == "presence" || type == "presence_update" ||
       type == "announcements" || type == "announcements_changed" ||
       (type == "device_invite" && handler->viewer_target_.empty())))
    runtime->local_host_->Send({{"op", "signal"}, {"message", s}});
#endif
  if (type == "presence" && j.contains("probe_id") && j.contains("power_v")) {
    // Power probes must not satisfy a normal desktop connection's presence check.
    if (!runtime->unattended_host_ && handler->viewer_target_.empty() &&
        runtime->power_endpoint_ && power::Hex(power::Field(j, "probe_id")))
      runtime->power_.Receive(std::move(j));
    return;
  }
  if (type == "power") {
    if (!handler->viewer_target_.empty() || !runtime->power_endpoint_) return;
    auto frame = power::Parse(s);
    if (!frame.is_object()) return;
#ifdef _WIN32
    if (runtime->unattended_host_ && runtime->local_host_) {
      auto& pipe = *runtime->local_host_;
      const auto generation = pipe.Generation();
      if (pipe.Connected()) {
        // One owner per request. Never fall back to SYSTEM on a failed relay.
        const auto [epoch, channel] = runtime->power_.Registration();
        if (power::Hex(channel) && runtime->local_gui_ready_)
          pipe.Send({{"op", "power_signal"}, {"epoch", epoch}, {"message", s}}, generation);
        return;
      }
    }
#endif
    runtime->power_.Receive(std::move(frame));
    return;
  }
  if (type == "wake_device_dispatch" || type == "wake_device_result") {
    if (!handler->viewer_target_.empty() || size > 1024) return;
#ifdef _WIN32
    // The signed-in user's GUI owns wake permissions, even when the
    // persistent Windows host owns the registration socket.
    if (runtime->unattended_host_) {
      if (runtime->local_host_) runtime->local_host_->Send({{"op", "signal"}, {"message", s}});
      return;
    }
#endif
    runtime->wake_.Receive(runtime->config_center_->ActiveServer().Key(), std::move(j));
    return;
  }
  if (type == "device_invite") {
    if (handler->viewer_target_.empty()) {
      try {
        runtime->ReceiveCloudInvite(j);
      } catch (const nlohmann::json::exception&) {
        LOG_WARN("Ignoring malformed temporary password response");
      }
    }
    return;
  }
  if (type == "join_delivery") {
    const auto props = runtime->FindRemoteSession(j.value("transmission_id", ""));
    if (props && props->peer_events_.get() == handler && !props->closing_)
      props->connection_auth_.Delivery(j.value("status", "") == "received");
    return;
  }
  if (type == "user_join_transmission" && j.contains("status") &&
      j["status"] == "failed" && j.contains("transmission_id") &&
      j["transmission_id"].is_string()) {
    const auto props = runtime->FindRemoteSession(j["transmission_id"].get<std::string>());
    if (props && props->peer_events_.get() == handler && !props->closing_) {
      const auto failure = props->connection_auth_.Rejected(j);
      if (failure == MiniRtcJoinFailureKindAuthenticationFailed &&
          props->used_saved_password_ && props->history_store_) {
        // Serialize with peer cleanup so the next Join sees the rejection
        // without doing filesystem work on the signaling thread.
        runtime->session_cleanup_queue_.PostTask(
            [store = props->history_store_, id = props->remote_id_,
             generation = props->history_generation_,
             revision = props->history_password_revision_] {
              store->RejectSavedPassword(id, generation, revision);
            });
      }
    }
  } else if (type == "announcements_changed") {
    runtime->announcements_.Refresh(j.contains("reset_pages") && j["reset_pages"] == true);
  } else if (type == "announcements") {
    runtime->announcements_.Receive(j);
  } else if (type == "presence" || type == "presence_update") {
    const auto receive = [&](const nlohmann::json& device) {
      const auto id = device.find("id");
      const auto online = device.find("online");
      if (id == device.end() || !id->is_string() || id->get_ref<const std::string&>().empty() ||
          online == device.end() || !online->is_boolean()) return;
      const auto& remote = id->get_ref<const std::string&>();
      runtime->device_presence_cache_.SetOnline(remote, online->get<bool>());
#ifdef _WIN32
      if (!handler->presence_id_.empty()) return;  // Never complete an interactive probe.
#endif
      std::lock_guard lock(runtime->pending_presence_probe_mutex_);
      if (runtime->pending_presence_probe_ && runtime->pending_presence_remote_id_ == remote) {
        runtime->pending_presence_result_ready_ = true;
        runtime->pending_presence_online_ = online->get<bool>();
      }
    };
    if (type == "presence_update") {
      receive(j);
    } else if (auto devices = j.find("devices"); devices != j.end() && devices->is_array()) {
      for (const auto& device : *devices) receive(device);
    }
  } else if (type == "change_password") {
    std::lock_guard<std::mutex> lock(runtime->password_change_mutex_);
    if (!runtime->password_change_pending_) {
      LOG_WARN("Ignore unexpected password change response");
      return;
    }

    if (!j.contains("request_id") || !j["request_id"].is_string() ||
        j["request_id"].get<std::string>() !=
            runtime->pending_password_change_request_id_) {
      LOG_WARN("Ignore password change response with unexpected request id");
      return;
    }

    if (j.contains("user_id") && j["user_id"].is_string()) {
      const std::string response_user_id = j["user_id"].get<std::string>();
      if (!response_user_id.empty() &&
          response_user_id != runtime->client_id_) {
        LOG_WARN("Ignore password change response for unexpected device");
        return;
      }
    }

    runtime->password_change_succeeded_ =
        j.contains("status") && j["status"].is_string() &&
        j["status"].get<std::string>() == "success";
    runtime->password_change_error_ =
        j.contains("reason") && j["reason"].is_string()
            ? j["reason"].get<std::string>()
            : "Password change failed";
    // A rejected replay cannot tell us whether the original request committed.
    runtime->password_change_result_uncertain_ = runtime->password_change_recovery_ &&
                                                !runtime->password_change_succeeded_;
    runtime->password_change_result_ready_ = true;
  }
}

void PeerEventHandler::OnSignalStatus(MiniRtcSignalStatus status, const char* user_id,
                                      size_t user_id_size, void* user_data) {
  using RecoveryAction = GuiRuntime::CredentialRecoveryAction;
  auto* handler = static_cast<PeerEventHandler*>(user_data);
  if (!handler) return;
  auto callback = handler->EnterCallback();
  if (!callback || !handler->CurrentRegistration()) return;
  GuiRuntime* runtime = &handler->owner_;
  if (runtime->config_center_->IsIpDirectOnly()) return;

#ifdef _WIN32
  if (!handler->presence_id_.empty()) {
    const bool online = status == MiniRtcSignalConnected;
    runtime->device_presence_cache_.SetSignalConnected(online);
    if (online) runtime->need_to_send_recent_connections_ = true;
    handler->presence_connected_ = online;
    return;
  }
#endif
  // The managed desktop mirrors the registration owner's status over IPC.
  if (runtime->managed_host_frontend_ && handler->viewer_target_.empty()) return;
  std::string client_id(user_id, user_id_size);
  if (handler->viewer_target_.empty() && runtime->power_endpoint_)
    runtime->power_.Registered(status == MiniRtcSignalConnected && client_id == runtime->client_id_
                                   ? handler->device_login_.PowerInstance() : "");
  if (handler->viewer_target_.empty() && client_id == runtime->client_id_) {
    runtime->announcements_.SetConnected(status == MiniRtcSignalConnected);
    runtime->signal_status_ = status;
    runtime->device_presence_cache_.SetSignalConnected(
        status == MiniRtcSignalConnected);
#ifdef _WIN32
    if (runtime->unattended_host_ &&
        (status == MiniRtcSignalFailed || status == MiniRtcSignalClosed ||
         status == MiniRtcSignalServerClosed || status == MiniRtcSignalTlsCertError)) {
      runtime->id_router_.RegistrationClosed();
    }
#endif
    if (MiniRtcSignalConnecting == status) {
      runtime->signal_connected_ = false;
    } else if (MiniRtcSignalConnected == status) {
      runtime->signal_connected_ = true;
#ifdef __APPLE__
      runtime->live_displays_dirty_ = true;
#endif
      runtime->refresh_cloud_invite_ = true;
      runtime->need_to_send_recent_connections_ = true;
      LOG_INFO("Connected to signal server");
      handler->SendClientInfo();
      std::lock_guard<std::mutex> lock(runtime->password_change_mutex_);
      if (runtime->credential_recovery_in_progress_) {
        if (!handler->device_login_.UsedPassword()) {
          runtime->credential_recovery_action_ = RecoveryAction::ResumePending;
        } else if (runtime->credential_recovery_attempt_pending_) {
          runtime->credential_recovery_action_ = RecoveryAction::PromotePending;
        } else {
          runtime->credential_recovery_action_ = RecoveryAction::ClearPending;
        }
      }
    } else if (MiniRtcSignalFailed == status) {
      runtime->signal_connected_ = false;
      std::lock_guard<std::mutex> lock(runtime->password_change_mutex_);
      if (runtime->credential_recovery_in_progress_ &&
          runtime->credential_recovery_attempt_pending_) {
        runtime->credential_recovery_action_ = RecoveryAction::RetryActive;
      }
    } else if (MiniRtcSignalClosed == status) {
      runtime->signal_connected_ = false;
    } else if (status == MiniRtcSignalReconnecting || status == MiniRtcSignalServerRestarting) {
      runtime->signal_connected_ = false;
    } else if (MiniRtcSignalServerClosed == status) {
      runtime->signal_connected_ = false;
    } else if (MiniRtcSignalTlsCertError == status) {
      runtime->signal_connected_ = false;
    }
  } else {
    if (handler->viewer_target_.empty()) return;
    auto props = runtime->FindRemoteSession(handler->viewer_target_);
    if (!props || props->closing_ || props->peer_events_.get() != handler) return;
    props->signal_status_ = status;
    if (MiniRtcSignalConnecting == status) {
      props->signal_connected_ = false;
    } else if (MiniRtcSignalConnected == status) {
      props->signal_connected_ = true;
      LOG_INFO("Connected to signal server");
      handler->SendClientInfo(props->peer_);
    } else if (MiniRtcSignalFailed == status) {
      props->signal_connected_ = false;
    } else if (MiniRtcSignalClosed == status) {
      props->signal_connected_ = false;
    } else if (status == MiniRtcSignalReconnecting || status == MiniRtcSignalServerRestarting) {
      props->signal_connected_ = false;
    } else if (MiniRtcSignalServerClosed == status) {
      props->signal_connected_ = false;
    } else if (MiniRtcSignalTlsCertError == status) {
      props->signal_connected_ = false;
    }
  }
}

void PeerEventHandler::OnIceFailure(MiniRtcIceFailure failure, const char* id,
                                    size_t size, void* context) {
  // For ID viewers a classified failure replaces the generic Failed callback.
  DispatchConnectionStatus(MiniRtcConnectionFailed, id, size, context, 0, failure);
}

void PeerEventHandler::OnRenegotiation(const MiniRtcRenegotiationEvent* event, void* context) {
#ifdef __APPLE__
  auto* handler = static_cast<PeerEventHandler*>(context);
  if (!handler || !event || !handler->viewer_target_.empty()) return;
  auto callback = handler->EnterCallback();
  if (!callback) return;
  auto& runtime = handler->owner_;
  const auto id = handler->ConnectionKey(event->remote_id, event->remote_id_size);
  if (id.empty()) return;
  std::shared_lock peers(runtime.remote_sessions_mutex_);
  if (runtime.ControllerEventsLocked(id).get() != handler) return;
  std::unique_lock lock(runtime.connection_status_mutex_);
  if (event->status == MiniRtcRenegotiationReady) {
    runtime.controller_hosts_[id].video.Observe(*event);
  } else {
    const auto host = runtime.controller_hosts_.find(id);
    if (host == runtime.controller_hosts_.end()) return;
    host->second.video.Observe(*event);
  }
  runtime.live_displays_dirty_ = true;
#endif
}

void PeerEventHandler::OnConnectionStatus(MiniRtcConnectionStatus status,
                                          const char* user_id, size_t size,
                                          void* context) {
  auto* handler = static_cast<PeerEventHandler*>(context);
  if (!handler) return;
  if (handler->direct_bound_) {
    auto callback = handler->EnterCallback();
    if (callback)
      if (auto session = handler->direct_.lock()) session->Status(status);
    return;
  }
#ifdef _WIN32
  if (handler->endpoint_epoch_ && (status == MiniRtcConnectionClosed ||
      status == MiniRtcConnectionDisconnected || status == MiniRtcConnectionFailed ||
      status == MiniRtcConnectionProxyRelayUnavailable)) {
    auto callback = handler->EnterCallback();
    if (callback) handler->endpoint_closed_ = true;
    return;
  }
#endif
  DispatchConnectionStatus(status, user_id, size, context);
}

void PeerEventHandler::DispatchConnectionStatus(MiniRtcConnectionStatus status,
                                                const char* user_id,
                                                const size_t user_id_size,
                                                void* user_data, int64_t connected_at,
                                                MiniRtcIceFailure failure) {
  auto* handler = static_cast<PeerEventHandler*>(user_data);
  if (!handler) return;
  auto callback = handler->EnterCallback();
  if (!callback) return;
  handler->ProcessConnectionStatus(status, handler->ConnectionKey(user_id, user_id_size),
                                   connected_at, failure);
}

void PeerEventHandler::ProcessConnectionStatus(MiniRtcConnectionStatus status,
                                                const std::string& remote_id,
                                                int64_t connected_at, MiniRtcIceFailure failure) {
  auto* handler = this;
  auto* runtime = &owner_;
  const bool disconnected = status == MiniRtcConnectionDisconnected ||
                            status == MiniRtcConnectionProxyRelayUnavailable ||
                            status == MiniRtcConnectionFailed ||
                            status == MiniRtcConnectionClosed;

  std::shared_ptr<GuiRuntime::RemoteSession> props;
  {
    std::shared_lock lock(runtime->remote_sessions_mutex_);
    auto it = runtime->remote_sessions_.find(remote_id);
    if (it != runtime->remote_sessions_.end() && it->second->peer_events_.get() == handler) {
      props = it->second;
    }
  }

  if (!handler->viewer_target_.empty() &&
      (handler->viewer_target_ != remote_id || !props || props->closing_)) return;
  if (status == MiniRtcConnectionConnected)
    runtime->transfers_.Connected(handler, remote_id);
  else if (disconnected)
    runtime->transfers_.Interrupt(handler, remote_id);

  if (!handler->IsDirect() && !disconnected && runtime->config_center_->IsIpDirectOnly()) return;
  bool files_only = false;
  if (!props) {
    if (status == MiniRtcConnectionConnected) {
      const auto wire = handler->WireId(remote_id);
      files_only = runtime->UsesHostMirror(remote_id)
          ? runtime->IsFileController(remote_id)
          : MiniRtcIsDataOnly(handler->BoundPeer(runtime->peer_), wire.data(), wire.size());
      if (files_only) {
        std::unique_lock lock(runtime->connection_status_mutex_);
        runtime->file_controllers_.insert(remote_id);
      }
      if (!runtime->BeginControllerTrust(remote_id, handler)) return;
      if (connected_at <= 0) connected_at = std::time(nullptr);
      if (!files_only) runtime->BeginDisplayResolutionStartup(remote_id, handler);
    } else {
      runtime->ForgetControllerTrust(remote_id, handler);
      std::lock_guard lock(runtime->display_resolution_commands_mutex_);
      std::erase_if(runtime->display_resolution_commands_, [&](const auto& request) {
        return request.remote_id == remote_id;
      });
      runtime->initial_display_resolutions_.erase(remote_id);
    }
#ifdef _WIN32
    if (runtime->unattended_host_) {
      std::lock_guard lock(runtime->local_host_state_mutex_);
      if (status == MiniRtcConnectionConnecting ||
          status == MiniRtcConnectionGathering) {
        // Keep early host info across negotiation callbacks. A new negotiation
        // for an admitted ID must discard the previous session's capabilities.
        auto& info = runtime->local_controller_info_[remote_id];
        if (info.contains("epoch")) info.clear();
      } else if (status == MiniRtcConnectionConnected) {
        auto& info = runtime->local_controller_info_[remote_id];
        if (!info.contains("epoch")) {
          info["epoch"] = handler->endpoint_epoch_ ? handler->endpoint_epoch_ : ++runtime->next_controller_epoch_;
          LOG_INFO("ID admission owner=host epoch={}", info["epoch"].get<uint64_t>());
          info["connected_at"] = connected_at;
          info["files_only"] = files_only;
        }
      } else if (disconnected) {
        if (auto entry = runtime->local_controller_info_.find(remote_id);
            entry != runtime->local_controller_info_.end() && runtime->local_host_)
          runtime->local_host_->ReportPayload(remote_id, entry->second.value("epoch", uint64_t{0}), "host");
        runtime->local_controller_info_.erase(remote_id);
      }
    }
#endif
  }

  if (props) {
    runtime->is_client_mode_ = true;
    if (status != MiniRtcConnectionConnected) {
      auto& state = props->unlock_;
      std::lock_guard lock(state.mutex);
      state.to_save.reset();
      state.expected_nonce.clear();
      state.offer = {};
      state.saved.reset();
      state.notice.clear();
      state.step = unlock::Step::idle;
    }
    const auto previous_status = props->connection_status_.exchange(status);
    if (failure == MiniRtcIceFailureDataOnlyUnsupported) props->files_unsupported_ = true;
    if (status != MiniRtcConnectionConnecting && status != MiniRtcConnectionGathering)
      props->connection_auth_.Complete();

    switch (status) {
      case MiniRtcConnectionConnected: {
        if (previous_status != MiniRtcConnectionConnected) {
          runtime->ResetRemoteServiceStatus(*props);
          std::lock_guard lock(props->remote_cursor_state_mutex_);
          props->remote_cursor_state_ = {};
          props->cursor_images_.Clear();
          props->remote_cursor_state_received_ = false;
          props->cursor_presentation_ = {};
        }

        // The first HostInfo can arrive before the host is ready to accept it.
        const auto msg = props->FilesOnly() ? runtime->FileHostInformation(true).dump()
            : runtime->BuildHostInformation(true, runtime->remote_display_settings_.GetResolutions(
                  props->device_preference_key_)).dump();
        const int ret = MiniRtcSendReliableDataFrame(
            props->peer_, msg.data(), msg.size(), runtime->control_data_label_.c_str());
        if (ret != 0) {
          LOG_WARN("Host information send failed, ret={}", ret);
        }
        props->connection_established_ = true;
        props->was_connected_ = true;
        props->recent_connection_dirty_ = true;
        break;
      }
      case MiniRtcConnectionDisconnected:
      case MiniRtcConnectionProxyRelayUnavailable:
      case MiniRtcConnectionFailed:
      case MiniRtcConnectionClosed: {
        runtime->keyboard_.ReleaseRemotePressedKeys(remote_id,
                                                    "connection_closed");
        props->connection_established_ = false;
        {
          std::unique_lock delivery(props->capture_delivery_mutex_);
          props->capture_since_us_ = 0;
          std::lock_guard lock(props->remote_version_mutex_);
          props->remote_host_info_received_ = false;
          props->lock_on_disconnect_.reset();
          props->other_controllers_connected_ = false;
          props->fixed_display_.reset();
          props->displays_.Reset();
          props->display_view_ = 0;
          props->capture_epoch_.reset();
          props->capture_display_ = -1;
          props->capture_state_ = GuiRuntime::RemoteSession::CaptureState::Live;
          props->disconnect_lock_request_ = {};
          props->display_windows_reported_ = false;
          props->virtual_display_ = {};
          props->display_windows_.SetDisplays(props->display_info_list_, {});
          props->display_info_list_.clear();
          props->wayland_share_ended_ = false;
          props->vdd_unavailable_ = false;
          props->relative_mouse_supported_ = false;
          props->precise_wheel_supported_ = false;
          props->side_buttons_supported_ = false;
          props->supports_text_input_ = false;
          props->keyboard_layout_mode_ = KeyboardLayoutMode::Physical;
          props->remote_app_version_.clear();
          props->remote_platform_ = HostPlatform::Unknown;
          props->key_mapper_ = {};
          props->key_profile_ = {};
          props->remote_update_dismissed_ = false;
        }
        props->net_traffic_stats_.Reset();
        props->received_video_stats_.Reset();
        props->received_display_ = -1;
        {
          std::lock_guard lock(props->gallery_frame_mutex_);
          props->gallery_video_latency_->Reset();
          props->gallery_frame_timing_ = {};
        }
        const auto last_path = props->traversal_mode_.exchange(MiniRtcTraversalUnknown);
        props->enable_mouse_control_ = false;
        props->display_windows_supported_ = false;
        props->display_input_supported_ = false;
        props->separate_display_cursor_supported_ = false;
        props->display_subscription_reset_ = true;
        props->preview_subscription_supported_ = false;
        props->preview_resolution_supported_ = false;
        props->preview_fps15_supported_ = false;
        props->high_frame_rate_supported_ = false;
        props->preview_bandwidth_supported_ = false;
        props->preview_needs_sync_ = true;
        props->audio_allowed_ = false;
        props->microphone_supported_ = false;
        {
          std::lock_guard lock(props->microphone_reply_mutex_);
          props->microphone_request_id_ = 0;
          props->microphone_reply_.reset();
        }
        handler->ClipboardText().Forget(remote_id);
        {
          // Serialize revocation with the UI's connected-state check and focus restore.
          std::unique_lock lock(runtime->remote_sessions_mutex_);
          props->clipboard_focused_ = false;
        }
        runtime->ResetRemoteServiceStatus(*props);
        {
          std::lock_guard lock(props->video_settings_mutex_);
          props->confirmed_frame_rate_ = {};
          props->applied_video_settings_.accepted = false;
          props->video_settings_supported_ = false;
          props->video_settings_pending_ = false;
          props->video_settings_failed_ = false;
        }
        {
          std::lock_guard lock(props->display_resolution_mutex_);
          props->display_resolution_ = {};
        }
        {
          std::lock_guard lock(props->remote_cursor_state_mutex_);
          props->remote_cursor_state_ = {};
          props->cursor_images_.Clear();
          props->remote_cursor_state_received_ = false;
          props->cursor_presentation_ = {};
        }

        std::shared_ptr<std::vector<unsigned char>> native_snapshot;
        int native_snapshot_width = 0;
        int native_snapshot_height = 0;
        bool needs_native_snapshot = false;
        {
          std::lock_guard<std::mutex> lock(props->video_frame_mutex_);
          needs_native_snapshot =
              !props->thumbnail_frame_ || props->thumbnail_frame_->empty();
        }
        if (needs_native_snapshot &&
            runtime->config_center_->IsSaveRemotePreviews()) {
          auto native_renderer = props->GetVideoRenderer();
          auto snapshot = std::make_shared<std::vector<unsigned char>>();
          if (native_renderer &&
              native_renderer->CopyLatestNv12(remote_id, snapshot.get(),
                                              &native_snapshot_width,
                                              &native_snapshot_height)) {
            native_snapshot = std::move(snapshot);
          }
        }
        {
          std::lock_guard<std::mutex> lock(props->video_frame_mutex_);
          LogVideoFrameDiagnostics(props->remote_id_, props->video_latency_->Reset());
          props->ResetVideoFramesLocked(/*keep_thumbnail=*/true);
          if (native_snapshot &&
              (!props->thumbnail_frame_ || props->thumbnail_frame_->empty())) {
            props->thumbnail_frame_ = std::move(native_snapshot);
            props->thumbnail_width_ = native_snapshot_width;
            props->thumbnail_height_ = native_snapshot_height;
          }
          props->stream_cleanup_pending_ = true;
        }
        auto native_renderer = props->GetVideoRenderer();
        if (native_renderer) {
          native_renderer->DiscardStream(remote_id);
        }
        runtime->NotifyVideoFrameReady(*props);

        if (status == MiniRtcConnectionClosed) {
          props->remote_close_pending_.store(true, std::memory_order_release);
        } else if (status == MiniRtcConnectionFailed && props->was_connected_) {
          // Publish after retiring input, audio and video. A path report alone
          // can offer a manual retry, but never authorizes an automatic Join.
          using Retry = GuiRuntime::RemoteSession::IceRetry;
          if (failure == MiniRtcIceFailureDirectConsentExpired ||
              failure == MiniRtcIceFailureRelayConsentExpired)
            props->ice_retry_ = Retry::ConsentExpired;
          else if (last_path == MiniRtcTraversalP2P)
            props->ice_retry_ = Retry::Manual;
        }

        break;
      }
      default:
        break;
    }
  } else {
    runtime->is_client_mode_ = false;
    if (disconnected) {
      runtime->HandleServerControllerDisconnected(remote_id, "connection_closed");
      return;
    }
    if (files_only) {
      // Keep admission, history and disconnect UI. Do not acquire a display,
      // privacy policy, remote input, microphone or screen-lock ownership.
      {
        std::unique_lock lock(runtime->connection_status_mutex_);
        if (runtime->connection_status_[remote_id] != MiniRtcConnectionConnected) {
          runtime->controller_connection_epochs_[remote_id] =
              ++runtime->next_controller_connection_epoch_;
          handler->RecordIncomingConnection(remote_id, connected_at);
        }
        runtime->connection_status_[remote_id] = status;
        runtime->incoming_controllers_changed_ = true;
      }
      if (!runtime->UsesHostMirror(remote_id)) runtime->AnnounceHostCapabilities(remote_id);
      return;
    }
    {
      std::unique_lock lock(runtime->connection_status_mutex_);
      if (!handler->IsDirect() && runtime->config_center_->IsIpDirectOnly()) return;
      if (status == MiniRtcConnectionConnected) {
        const auto previous = runtime->connection_status_.find(remote_id);
        if (previous == runtime->connection_status_.end() || previous->second != status) {
          runtime->controller_connection_epochs_[remote_id] =
              ++runtime->next_controller_connection_epoch_;
          // Start on the current capture. Subsequent switches belong only
          // to this connection, including when another viewer joins later.
          runtime->controller_displays_[remote_id] = {
              runtime->selected_display_.load(), !PrivacySessionPolicy::IsWebController(remote_id)};
          runtime->preview_subscriptions_.Remove(remote_id);
          handler->RecordIncomingConnection(remote_id, connected_at);
        }
        runtime->disconnect_lock_.Connected(remote_id);
        // Local privacy requires explicit desktop capability. Host info may
        // arrive before Connected; consume that saved capability here.
        const bool automatic_enable = runtime->privacy_sessions_.Connected(
            remote_id, runtime->config_center_->IsEnablePrivacyScreen());
        runtime->ApplyPrivacyAdmission(automatic_enable);
      }
      if (status != MiniRtcConnectionConnected &&
          runtime->controller_connection_epochs_.erase(remote_id)) {
        runtime->cursor_image_controllers_.erase(remote_id);
        runtime->controller_displays_.erase(remote_id);
#ifdef __APPLE__
        if (auto host = runtime->controller_hosts_.find(remote_id);
            host != runtime->controller_hosts_.end()) host->second.video = {};
        runtime->live_displays_dirty_ = true;
#endif
      }
      runtime->connection_status_[remote_id] = status;
      runtime->incoming_controllers_changed_ = true;
      if (status == MiniRtcConnectionConnected)
        runtime->remote_input_.Connect(remote_id);
#if _WIN32
      runtime->windows_rdp_handoff_connected_->store(std::any_of(
          runtime->connection_status_.begin(), runtime->connection_status_.end(),
          [](const auto& entry) { return entry.second == MiniRtcConnectionConnected; }),
          std::memory_order_relaxed);
#endif
      runtime->devices_.OnControllerConnectionsChanged(remote_id, handler->direct_);
    }

    if (status == MiniRtcConnectionConnected) {
#if _WIN32
      runtime->last_windows_service_status_tick_ = 0;
#endif
      if (!runtime->UsesHostMirror(remote_id))
        runtime->AnnounceHostCapabilities(remote_id);

      runtime->is_server_mode_ = true;
      runtime->devices_.StartSpeakerCapturer();
      runtime->remote_client_id_ = remote_id;
      if (!runtime->UsesHostMirror(remote_id))
        runtime->start_mouse_controller_ = true;
    }
  }
}

void PeerEventHandler::OnNetStatusReport(
    const char* client_id, size_t client_id_size, MiniRtcTraversalMode mode,
    const MiniRtcNetTrafficStats* net_traffic_stats, const char* user_id,
    const size_t user_id_size, void* user_data) {
  auto* handler = static_cast<PeerEventHandler*>(user_data);
  if (!handler) return;
  auto callback = handler->EnterCallback();
  if (!callback || !handler->CurrentRegistration()) return;
  GuiRuntime* runtime = &handler->owner_;

  if (!handler->IsDirect() && runtime->config_center_->IsIpDirectOnly()) return;

  if (handler->registration_generation_ && !runtime->managed_host_frontend_ &&
      client_id && client_id_size == 16 && client_id[9] == '@' &&
      user_id && std::string_view(user_id, user_id_size) == std::string_view(client_id, 9)) {
    const std::string identity(client_id, client_id_size);
    if (!runtime->settings_.StoreAuthenticated(handler->server_key_, identity, false, true)) {
      LOG_ERROR("Cannot save authenticated device identity");
      return;
    }
#if defined(__linux__) && !defined(__OHOS__)
    HeadlessConsole::Instance().SetIdentity(identity);
#endif
  }

  std::string remote_id = handler->ConnectionKey(user_id, user_id_size);
  auto props = runtime->FindRemoteSession(remote_id);
  if (!handler->viewer_target_.empty() &&
      (!props || props->closing_ || props->peer_events_.get() != handler)) return;
  if (!props) {
    bool report_codecs = false;
    {
      std::shared_lock lock(runtime->connection_status_mutex_);
      const auto status = runtime->connection_status_.find(remote_id);
      report_codecs = runtime->codec_status_controllers_.count(remote_id) != 0 &&
          status != runtime->connection_status_.end() &&
          status->second == MiniRtcConnectionConnected;
    }
    if (net_traffic_stats && report_codecs) {
      RemoteAction action{};
      action.type = ControlType::video_codec_status;
      std::snprintf(action.vcs.capture_method, sizeof(action.vcs.capture_method), "%s",
                    runtime->devices_.CaptureMethod());
      std::snprintf(action.vcs.encoder, sizeof(action.vcs.encoder), "%.*s",
                    static_cast<int>(sizeof(net_traffic_stats->video_encoder)),
                    net_traffic_stats->video_encoder);
      std::snprintf(action.vcs.hevc_timeout_stream, sizeof(action.vcs.hevc_timeout_stream), "%.*s",
                    static_cast<int>(sizeof(net_traffic_stats->hevc_timeout_stream)),
                    net_traffic_stats->hevc_timeout_stream);
      const auto message = action.to_json();
      // Report only to this controller, after releasing the status lock.
      runtime->SendControllerData(remote_id, message.data(), message.size(),
                                  runtime->control_data_label_.c_str());
    }
    return;
  }
  if (props->traversal_mode_ != mode) {
    props->net_traffic_stats_.ResetLatency();
    props->traversal_mode_ = mode;
    LOG_INFO("Net mode: [{}]", int(props->traversal_mode_.load()));
  }

  if (!net_traffic_stats) {
    return;
  }

  if (props->peer_events_.get() == handler)
    props->stream_liveness_.Observe(*net_traffic_stats);

  // only display client side net status if connected to itself
  if (!(runtime->peer_reserved_ && !strstr(client_id, "C-"))) {
    props->net_traffic_stats_.Store(*net_traffic_stats);
  }
}

bool GuiRuntime::SupportsClipboardWriteAck() const {
#ifdef _WIN32
  if (unattended_host_) return local_gui_ready_ && frontend_clipboard_sync_;
#endif
  return clipboard_.SyncEnabled();
}

nlohmann::json GuiRuntime::FileHostInformation(bool viewer) {
  auto action = MakeHostInformation(GetHostName(), {}, false, CROSSDESK_VERSION, ClientPlatform());
  action.i.supports_file_browser = UserSessionFeaturesAvailable();
  if (action.i.supports_file_browser) transfers_.AdvertiseResume(action.i);
  auto message = wire::ActionJson(action);
  FreeRemoteAction(action);
  if (viewer) message["device_trust_version"] = 1;
  return message;
}

nlohmann::json GuiRuntime::BuildHostInformation(bool advertise_trust,
    const std::vector<DisplayResolutionPreference>& preferences,
    const std::vector<DisplayResolutionInfo>* resolutions) {
  // macOS hosts publish the confirmed view for each controller at send time.
#ifdef __APPLE__
  auto displays = advertise_trust ? devices_.host_display_list() : std::vector<HostDisplay>{};
#else
  auto displays = devices_.host_display_list();
#endif
  auto action = MakeHostInformation(GetHostName(), displays,
      UserSessionFeaturesAvailable(), CROSSDESK_VERSION, ClientPlatform());
  action.display_resolutions = resolutions ? *resolutions : QueryHostDisplayResolutions();
#if defined(__linux__) && !defined(__OHOS__)
  if (!action.display_resolutions.empty()) {
    const auto& main = action.display_resolutions.front();
    LOG_INFO("X11 resolution matching: modes={} EVDI={} virtual={}", main.modes.size(),
             main.viewport_follow == ViewportFollow::isolate_exact, main.virtual_follow);
  }
#endif
  if (advertise_trust) action.display_updates_version = 1;
  action.preferred_display_resolutions = preferences;
  action.i.supports_video_settings = true;
#ifndef __OHOS__
  action.i.supports_microphone = UserSessionFeaturesAvailable();
#endif
  action.i.supports_high_frame_rate = ScreenCapturer::kSupportsHighFrameRate;
  action.i.supports_video_codec_status = true;
  // Controller HostInfo is sent after the receive side has entered Connected.
  action.i.supports_cursor_image = advertise_trust;
  action.i.supports_text_input = devices_.SupportsTextInput();
#ifndef __OHOS__
  action.i.supports_text_focus = !advertise_trust && CanQueryTextFocus();
#endif
  action.i.supports_native_touch = devices_.SupportsNativeTouch();
  action.i.supports_native_pen = devices_.SupportsNativePen();
  action.i.uses_wayland_pointer = devices_.UsesWaylandPointer();
  action.i.wayland_share_ended = !advertise_trust && devices_.WaylandShareEnded();
  action.i.supports_display_windows = devices_.SupportsDisplayWindows();
  action.i.can_create_virtual_display = !advertise_trust &&
      CanCreateVirtualDisplay(action.display_resolutions);
  action.i.supports_display_input = action.i.supports_display_windows;
  action.i.supports_separate_display_cursor = action.i.supports_display_windows;
  action.i.supports_relative_mouse = HostSupportsRelativeMouse();
  action.i.supports_precise_wheel = ClientPlatform() == HostPlatform::Windows;
  action.i.supports_side_buttons = true;
  action.i.supports_deskhub_preview = true;
  action.i.supports_deskhub_resolution = true;
  action.i.supports_deskhub_fps15 = true;
  action.i.supports_deskhub_bandwidth = true;
  action.i.supports_file_browser = UserSessionFeaturesAvailable();
  if (action.i.supports_file_browser) transfers_.AdvertiseResume(action.i);
  action.i.supports_chunked_clipboard_text = UserSessionFeaturesAvailable();
  action.i.supports_clipboard_write_ack = SupportsClipboardWriteAck();
#ifndef __OHOS__
  action.i.supports_file_drag_out = UserSessionFeaturesAvailable() && !action.i.uses_wayland_pointer &&
                                   SupportsFolderHitTesting();
  action.i.supports_file_clipboard = UserSessionFeaturesAvailable();
  action.i.supports_clipboard_folders = action.i.supports_file_clipboard;
  action.i.supports_clipboard_images = action.i.supports_file_clipboard;
#if defined(_WIN32) || defined(__APPLE__)
  action.i.supports_file_paste_request = action.i.supports_file_clipboard;
#endif
  action.i.file_clipboard_version = action.i.supports_file_clipboard ? 2 : 0;
#endif
  for (std::size_t i = 0; i < action.i.display_num; ++i)
    LOG_INFO("Local display [{}:{}] {}x{}", i + 1, action.i.display_list[i],
             action.i.right[i] - action.i.left[i], action.i.bottom[i] - action.i.top[i]);
  auto information = wire::ActionJson(action);
  FreeRemoteAction(action);
  // Older desktop builds advertise native directory RPC, but their Web
  // control router cannot carry it. Negotiate the Web route independently.
  information["host_info"]["supports_web_file_browser"] = UserSessionFeaturesAvailable();
  if (advertise_trust) information["device_trust_version"] = 1;
  return information;
}

void GuiRuntime::RefreshHostCapabilities() {
  for (const auto& id : ConnectedControllers(nullptr, true))
    if (!UsesHostMirror(id) && IsAuthorizedController(id))
      AnnounceHostCapabilities(id);
}

void GuiRuntime::AnnounceHostCapabilities(const std::string& id, uint64_t retry_connection) {
  if (IsFileController(id)) {
    const auto message = FileHostInformation(false).dump();
    SendControllerData(id, message.data(), message.size(), control_data_label_.c_str());
    return;
  }
#ifdef _WIN32
  if (DeferDisplayPublication()) return;
#endif
  if (ViewportPending()) return;
  auto message = BuildHostInformation();
#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
  {
    std::lock_guard lock(controller_trust_mutex_);
    const auto it = controller_trust_.find(id);
    if (it != controller_trust_.end() && it->second.locked_on_connect) {
#ifdef _WIN32
      message["windows_unlock_probe"] = true;
#else
      message["linux_unlock_probe"] = true;
#endif
    }
  }
#endif
  SendHostInformation(id, std::move(message), retry_connection);
}

#ifdef __APPLE__
void GuiRuntime::SyncMacHostInformation(const std::vector<std::string>& controllers) {
  const auto now = std::chrono::steady_clock::now();
  const bool prefer_key_events =
      devices_.MacInputMethodActive() || keyboard_.MacRelayActive();
  std::vector<std::string> changed;
  {
    std::shared_lock lock(connection_status_mutex_);
    for (const auto& id : controllers) {
      const auto it = controller_hosts_.find(id);
      if (it == controller_hosts_.end()) continue;
      const auto& host = it->second;
      const auto sub = controller_displays_.find(id);
      const bool publish = sub != controller_displays_.end() && sub->second.publish_view;
      if (now >= host.host_info_retry_at &&
          (publish || host.PrefersImeKeys(prefer_key_events) != host.advertised_key_events ||
           host.host_info_retry_at != std::chrono::steady_clock::time_point{}))
        changed.push_back(id);
    }
  }
  nlohmann::json message;
  for (const auto& id : changed) {
    if (!IsAuthorizedController(id)) continue;
    if (message.empty()) message = BuildHostInformation(false, {}, &last_display_resolutions_);
    SendHostInformation(id, message);
  }
}
#endif

#if defined(__linux__) && !defined(__OHOS__)
void GuiRuntime::RetryX11HostInformation() {
  const auto now = std::chrono::steady_clock::now();
  std::vector<std::pair<std::string, uint64_t>> due;
  {
    std::unique_lock publish(host_information_mutex_, std::try_to_lock);
    if (!publish || x11_host_info_retries_.empty()) return;
    std::shared_lock lock(connection_status_mutex_);
    std::erase_if(x11_host_info_retries_, [&](const auto& entry) {
      const auto& [id, retry] = entry;
      const auto current = controller_connection_epochs_.find(id);
      if (current == controller_connection_epochs_.end() || current->second != retry.connection)
        return true;
      if (now >= retry.due) due.emplace_back(id, retry.connection);
      return false;
    });
  }
  // Rebuild the current snapshot. A failed waiting notification must never
  // replace the desktop layout if the agent attached during the backoff.
  for (const auto& [id, connection] : due)
    if (IsAuthorizedController(id)) AnnounceHostCapabilities(id, connection);
}
#endif

void GuiRuntime::SendHostInformation(const std::string& id, nlohmann::json information,
                                     [[maybe_unused]] uint64_t retry_connection) {
  // Sample changing settings in send order, including when an older display
  // enumeration completes after a settings change or a controller admission.
  std::lock_guard publish(host_information_mutex_);
#if defined(__linux__) && !defined(__OHOS__)
  uint64_t x11_connection = 0;
#endif
  information["host_info"]["supports_clipboard_write_ack"] = SupportsClipboardWriteAck();
#ifdef _WIN32
  // A persistent host shares the GUI's selected adapter only while attached.
  wake_.Offer(information["host_info"]);
#endif
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  // A mirrored frontend passes its metadata through the transport owner.
  if (!UsesHostMirror(id)) {
    std::shared_lock lock(connection_status_mutex_);
    auto& host = information["host_info"];
    bool other = HasOtherLockControllers();
#ifdef _WIN32
    // The capture owner also stamps metadata relayed from the user session.
    // Window matching failures belong only to the requesting connection.
    const auto connection = controller_connection_epochs_.find(id);
    if (headless_vdd_unavailable_ || (connection != controller_connection_epochs_.end() &&
        connection->second == virtual_follow_.failed_connection))
      host["vdd_unavailable"] = true;
    else
      host.erase("vdd_unavailable");
#endif
#if defined(__linux__) && !defined(__OHOS__)
    if (greeter_) {
      // The X11 service has only one capture stream at a time. Direct LAN
      // viewers use a different capturer and do not restrict its selection.
      if (x11_host_) {
        const auto it = controller_connection_epochs_.find(id);
        if (it != controller_connection_epochs_.end()) x11_connection = it->second;
        if (retry_connection) {
          // An intervening successful send or a reconnect supersedes this retry.
          const auto pending = x11_host_info_retries_.find(id);
          if (x11_connection != retry_connection || pending == x11_host_info_retries_.end() ||
              pending->second.connection != retry_connection ||
              pending->second.due > std::chrono::steady_clock::now()) return;
        }
        const auto capture = x11_host_->CurrentCapture();
        host["capture_epoch"] = capture.epoch;
        host["active_display"] = capture.slot;
        if (!capture.epoch || controller_displays_.size() > 1)
          host["fixed_display"] = capture.slot;
      }
      // An absent policy hides manual lock on the login screen. Only the
      // attached desktop can report its preferences and other LAN viewers.
      const auto policy = x11_host_ ? x11_host_->LockPolicy() : std::nullopt;
      if (policy) {
        host["lock_on_disconnect"] = policy->automatic;
        other |= policy->other_controllers;
      } else {
        host.erase("lock_on_disconnect");
      }
    } else
#endif
      host["lock_on_disconnect"] = config_center_->IsLockOnDisconnect();
    if (other) host["other_controllers_connected"] = true;
    else host.erase("other_controllers_connected");
  }
#endif
#ifdef __APPLE__
  ProjectDisplayInformation(id, information.at("host_info"));
  std::optional<bool> key_events;
  bool legacy_ime_hint = false;
  {
    std::shared_lock lock(connection_status_mutex_);
    const auto peer = controller_hosts_.find(id);
    if (peer != controller_hosts_.end()) {
      key_events = peer->second.PrefersImeKeys(
          devices_.MacInputMethodActive() || keyboard_.MacRelayActive());
      legacy_ime_hint = peer->second.NeedsLegacyImeHint();
    }
  }
  // Legacy desktop controllers only understand the text capability. Mobile
  // system keyboards still need it for committed text while an IME is active.
  auto& info = information["host_info"];
  if (key_events.has_value() && info["supports_text_input"] == true) {
    info["prefers_ime_keys"] = *key_events;
    if (*key_events && legacy_ime_hint) info["supports_text_input"] = false;
  }
#endif
  const auto message = information.dump();
  const int ret = SendControllerData(id, message.data(), message.size(), control_data_label_.c_str());
#if defined(__linux__) && !defined(__OHOS__)
  if (x11_connection) {
    if (ret == 0 || !IsAuthorizedController(id)) {
      x11_host_info_retries_.erase(id);
    } else {
      auto& retry = x11_host_info_retries_[id];
      if (!retry_connection) retry = {x11_connection};
      // A viewer paused at login needs the desktop announcement even if
      // nothing else changes. Retry until the reliable channel accepts it.
      retry.due = std::chrono::steady_clock::now() + retry.delay;
      retry.delay = std::min(retry.delay * 2, std::chrono::milliseconds(4000));
    }
  }
#endif
#ifdef __APPLE__
  std::unique_lock lock(connection_status_mutex_);
  if (auto peer = controller_hosts_.find(id); peer != controller_hosts_.end()) {
    if (ret == 0) peer->second.advertised_key_events = key_events;
    peer->second.host_info_retry_at = ret == 0 ? std::chrono::steady_clock::time_point{}
        : std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
  }
#endif
  if (ret != 0) LOG_WARN("Host information send failed, ret={}", ret);
}

}  // namespace crossdesk
