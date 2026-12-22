#include "application/gui_application.h"

#include <SDL3/SDL_timer.h>
#include <stream_names.h>
#include <file_transfer_format.h>
#include <web_clipboard_protocol.h>
#include <algorithm>
#include <set>
#include <string_view>
#include <utility>

#include "features/settings/follow_controller_resolution.h"
#include "interactive_desktop.h"
#include "service_host.h"
#include "signal_server_settings.h"
#include "localization.h"
#include "rd_log.h"
#include "platform/windows/screen_capturer/dxgi_cursor_state.h"

namespace crossdesk {
namespace {
using Json = nlohmann::json;
Json DeviceInfo(const TrustedDevices::Device& device) {
  return {{"key", device.public_key}, {"name", device.name}, {"device", device.device_id}};
}
TrustedDevices::Device ReadDevice(const Json& message) {
  return {message.at("key").get<std::string>(), message.at("name").get<std::string>(),
          message.at("device").get<std::string>()};
}
// Return protocol feedback for this particular operation. A failed local
// relay must not revoke another transfer or disconnect unrelated GUI peers.
std::optional<std::pair<std::string, std::string>> RelayFailure(
    const std::string& stream, const char* data, size_t size) {
  if (stream == kClipboardFilesStream) {
    auto reply = ClipboardFileTransfer::RelayFailure(data, size);
    if (!reply.empty()) return std::pair{stream, std::move(reply)};
  } else if (stream == kFileStream) {
    FileChunkView chunk;
    if (DecodeFileChunk(data, size, &chunk) && !(chunk.header.flags & kFileCancelFlag)) {
      const auto ack = EncodeFileTransferAck({kFileAckMagic, chunk.header.file_id, 0,
                                              chunk.header.total_size, 2});
      return std::pair{std::string(kFileFeedbackStream), std::string(ack.data(), ack.size())};
    }
  } else if (stream == kFileFeedbackStream) {
    FileTransferAck ack;
    if (DecodeFileTransferAck(data, size, &ack)) {
      const auto cancel = EncodeFileCancel(ack.file_id, ack.total_size);
      return std::pair{std::string(kFileStream), std::string(cancel.begin(), cancel.end())};
    }
  } else if (stream == kControlStream && size <= 60000 &&
             std::string_view(data, size).find("file_browser") != std::string_view::npos) {
    const auto request = Json::parse(data, data + size, nullptr, false);
    if (request.is_object() && request.value("type", Json{}) == "file_browser" &&
        request.contains("id") && request["id"].is_number_unsigned() &&
        request.value("op", Json{}) != "reply") {
      const Json reply{{"type", "file_browser"}, {"version", 1}, {"op", "reply"},
                       {"id", request["id"]}, {"ok", false}, {"error", "disconnected"}};
      return std::pair{stream, reply.dump()};
    }
  }
  return {};
}
}  // namespace

bool GuiRuntime::SendLocalHostCommand(Json message) {
  return local_host_ && local_host_->Send(message);
}

void GuiRuntime::SendLocalHostHello() {
  bool lan_controller;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    lan_controller = !lan_controllers_.empty();
  }
  const bool clipboard_sync = clipboard_.SyncEnabled();
  Json hello{{"op", "hello"}, {"rtc_endpoint", kRtcEndpointVersion},
          {"lan_controller", lan_controller}, {"clipboard_sync", clipboard_sync},
          {"privacy_on_connect", config_center_->IsEnablePrivacyScreen()},
          {"privacy_display_off", config_center_->GetPrivacyScreenMode() == PrivacyScreenMode::display_off},
          {"privacy_requested", privacy_.Requested() || config_center_->IsEnablePrivacyScreen()}};
  wake_.Offer(hello);
  if (local_host_->Send(hello)) {
    reported_lan_controller_ = lan_controller;
    reported_clipboard_sync_ = clipboard_sync;
  }
}

bool GuiRuntime::ForwardUserSessionData(const std::string& id,
    const std::string& stream, const char* data, size_t size, bool trusted) {
  if (!trusted && stream != control_data_label_) return true;
  const bool user_stream = stream == file_label_ || stream == file_feedback_label_ ||
      stream == clipboard_label_ || stream == web_clipboard::kStream ||
      stream == kClipboardFilesStream;
  Json action;
  if ((stream == control_data_label_ || stream == kWebControlStream) && size <= 65536)
    action = Json::parse(data, data + size, nullptr, false);
  const auto type = action.is_object() ? action.value("type", Json{}) : Json{};
  const bool host_info = type == static_cast<int>(ControlType::host_infomation);
  const bool preview = type == "deskhub_preview";
  const bool user_control = type == "file_browser" ||
      (stream == control_data_label_ && type == static_cast<int>(ControlType::microphone_request)) ||
      type == static_cast<int>(ControlType::privacy_command) ||
      type == static_cast<int>(ControlType::super_screen_command);
  const bool audio = type == static_cast<int>(ControlType::audio_capture) &&
      action.contains("audio_capture") && action.at("audio_capture").is_boolean();
  uint64_t epoch = 0;
  int64_t connected_at = 0;
  {
    std::lock_guard lock(local_host_state_mutex_);
    const auto found = local_controller_info_.find(id);
    if (found == local_controller_info_.end()) return user_stream || user_control;
    // Android can request audio while admission is pending. Keep only the
    // listening preference; the GUI receives it once this session is admitted.
    const bool admitted = found->second.contains("epoch");
    if (admitted && !trusted) return true;
    if (audio) found->second["legacy_audio"] = action.at("audio_capture");
    if (!admitted) {
      // The first status snapshot after admission will carry this metadata.
      // Commands and user data must not reach the GUI before then.
      if (host_info) found->second["host_info"] = std::move(action);
      return user_stream || user_control;
    }
    epoch = found->second.at("epoch");
    connected_at = found->second.value("connected_at", int64_t{0});
    if (host_info) found->second["host_info"] = action;
    if (preview) found->second["preview"] = action;
  }
  if (local_gui_ready_ && local_host_ &&
      (user_stream || user_control || host_info || preview || audio)) {
    // IPC uses the native label; the Web alias belongs to the SCTP boundary.
    const auto& forwarded_stream = stream == kWebControlStream ? control_data_label_ : stream;
    if (!local_host_->Send({{"op", "data"}, {"id", id}, {"epoch", epoch},
        {"connected_at", connected_at}, {"stream", forwarded_stream},
        {"bytes", Json::binary(std::vector<uint8_t>(data, data + size))}})) {
      if (auto failure = RelayFailure(stream, data, size)) {
        const auto& [label, response] = *failure;
        SendControllerData(id, response.data(), response.size(), label.c_str());
        return true;
      }
      LOG_WARN(
          "Cannot forward user-session data on {}; reconnecting local frontend",
          stream);
      local_gui_ready_ = false;
      wake_.UseFrontendOffer({});
      // Reset the mirrored sessions so an incomplete reliable stream fails
      // explicitly. Never fall through to file/clipboard handling as SYSTEM.
      local_host_->Reconnect();
    }
  }
  return user_stream || user_control;
}

bool GuiRuntime::ManagedPowerReady() const {
  const auto& snapshot = local_host_status_;
  const auto& status = snapshot.values;
  return managed_host_frontend_ && local_host_ && local_host_->Connected() &&
         power_pipe_generation_ == local_host_->Generation() &&
         local_status_deadline_ > GetTickCount64() &&
         status.value("power_supported", false) && !status.value("server_switching", true) &&
         !status.value("update_maintenance", true) && !status.value("password_pending", true) &&
         !snapshot.config_dirty && !snapshot.trusted_dirty && !snapshot.identity_dirty &&
         !snapshot.controllers_dirty && pending_local_config_.is_null() &&
         status.value("server_key", "") == config_center_->ActiveServer().Key();
}

void GuiRuntime::SyncManagedPower() {
  // Reset on IPC replacement as well as on a fresh login to the same server.
  const auto& status = local_host_status_.values;
  const auto pipe = local_host_ && local_host_->Connected() && !status.empty()
                        ? local_host_->Generation() : uint64_t{};
  const auto epoch = status.value("power_epoch", uint64_t{});
  auto channel = status.value("online", false) ? status.value("power_channel", "") : std::string{};
  if (pipe == power_pipe_generation_ && epoch == power_host_epoch_ && channel == power_host_channel_)
    return;
  power_pipe_generation_ = pipe;
  power_host_epoch_ = epoch;
  power_host_channel_ = std::move(channel);
  power_.Registered(power_host_channel_);
}

bool GuiRuntime::SendManagedPower(const Json& message) {
  if (!ManagedPowerReady() || !IdConnectionsAllowed() || !signal_connected_ ||
      !power::Hex(power_host_channel_)) return false;
  return local_host_->Send({{"op", "power_signal"}, {"epoch", power_host_epoch_},
                            {"message", message.dump()}}, power_pipe_generation_);
}

void GuiRuntime::PublishLocalHostStatus() {
  if (!local_host_ || !local_gui_ready_) return;
  Json controllers = Json::object();
  for (const auto& id : ConnectedControllers()) {
    if (!IsAuthorizedController(id)) continue;
    Json info;
    {
      std::lock_guard lock(local_host_state_mutex_);
      const auto found = local_controller_info_.find(id);
      if (found == local_controller_info_.end() || !found->second.contains("epoch")) continue;
      info = found->second;
    }
    if (auto device = VerifiedController(id)) info["verified"] = DeviceInfo(*device);
    controllers[id] = std::move(info);
  }
  bool password_pending = false;
  {
    std::lock_guard lock(password_change_mutex_);
    password_pending = password_change_pending_ || credential_recovery_in_progress_;
  }
  Json status{{"op", "status"}, {"online", signal_connected_.load()},
      {"server_restarting", signal_status_ == MiniRtcSignalServerRestarting},
      {"server_key", config_center_->ActiveServer().Key()},
      {"registration", registration_generation_.load()},
      {"legacy_id", settings_.UnassignedIdentity().substr(0, 9)},
      {"server_switching", server_switching_.load()},
      {"tls_error", signal_status_ == MiniRtcSignalTlsCertError},
      {"network_time", static_cast<int>(network_time_)},
      {"identity", server_switching_ ? std::string{} : settings_.ActiveIdentity()}, {"self_hosted", config_center_->IsSelfHosted()},
      {"controllers", std::move(controllers)},
      {"capture", screen_capturer_is_started_ && host_capture_tick_ != 0 &&
                  SDL_GetTicks() - host_capture_tick_.load() < 2000},
      {"privacy_virtual_frame", privacy_.DisplayOffFrameTime()},
      {"cursor_owned", devices_.OwnsNativeCursor()},
      {"password_pending", password_pending || settings_.HasPendingPasswordChange()}, {"identity_rejected", CanRegisterDevice()}};
  // Read the lock before checking the routes. Once locked, new ID and LAN
  // sessions cannot enter the service while the GUI exits for installation.
  const auto [power_epoch, channel] = power_.Registration();
  status["power_supported"] = power_endpoint_.load();
  status["power_epoch"] = power_epoch;
  status["power_channel"] = channel;
  status["update_maintenance"] = UpdateMaintenanceActive();
  status["update_idle"] = !HasActiveSession() && !password_pending && !server_switching_;
  // Settings/trust mutations invalidate this profile; reattachment sends a
  // full snapshot. Frequent heartbeats carry only changed large fields.
  // Do not advertise IP-only until MiniRTC has finished destroying its peers.
  // A JSON null is an explicit transition; an absent field identifies older hosts.
  status["ip_direct_only"] = IdConnectionsAllowed() ? Json(false)
      : IdConnectionsStopped() ? Json(true) : Json(nullptr);
  status["ip_direct_enabled"] = config_center_->IsIpDirectEnabled();
  status["ip_cleanup_failed"] = IdPeerCleanupFailed();
  const bool refresh_profile = local_host_profile_dirty_.exchange(false);
  if (refresh_profile) {
    // The GUI reads these fixed log files under its own Windows token.
    const auto directory = std::filesystem::path(dll_log_path_).u8string();
    status["diagnostic_log_directory"] = std::string(directory.begin(), directory.end());
    // The WGC DLL, service and session helpers use PathManager under their
    // process account, independently of the unattended runtime's log sink.
    const auto components = path_manager_->GetLogPath().u8string();
    status["diagnostic_component_log_directory"] = std::string(components.begin(), components.end());
    status["config"] = config_center_->ExportSharedHostConfig();
    auto& trusted = status["trusted"] = Json::array();
    if (trusted_devices_)
      for (const auto& device : trusted_devices_->List()) trusted.push_back(DeviceInfo(device));
  }
  for (const char* field : {"config", "trusted", "controllers"}) {
    if (status.contains(field) && local_host_status_.values.contains(field) &&
        status.at(field) == local_host_status_.values.at(field)) status.erase(field);
  }
  if (local_host_->Send(status)) local_host_status_.values.update(status);
  else if (refresh_profile) local_host_profile_dirty_ = true;
}

void GuiApplication::PollHostPresence(uint64_t now) {
  if (!host_presence_worker_) {
    host_presence_worker_ = std::make_unique<ServiceQueryWorker>([](const std::string&) {
      ServiceQueryResult result;
      result.response = QueryCrossDeskService("host-presence", 500);
      return result;
    });
  }
  if (auto result = host_presence_worker_->Take()) {
    const auto status = Json::parse(result->response, nullptr, false);
    service_host_online_.reset();
    service_host_in_other_session_ = false;
    if (status.is_object() && status.contains("ok") && status["ok"] == true &&
        status.contains("online") && status["online"].is_boolean() &&
        status.contains("session_id") && status["session_id"].is_number_unsigned()) {
      service_host_online_ = status["online"].get<bool>();
      service_host_restarting_ = status.contains("server_restarting") && status["server_restarting"] == true;
      service_host_in_other_session_ = !IsCurrentProcessSession(status["session_id"].get<DWORD>());
    }
  }
  if (now >= next_host_presence_query_) {
    host_presence_worker_->RequestStatus();
    next_host_presence_query_ = now + 2000;
  }
}

void GuiApplication::TickLocalHost() {
  if (!local_host_) return;
  if (unattended_host_ && endpoint_reset_requested_.exchange(false)) {
    id_router_.DetachGui(true);
    AnnounceEndpoint();
  }
  TickEndpointPeers();
  const auto error = [this](const std::string& message) {
    if (unattended_host_) local_host_->Send({{"op", "error"}, {"message", message}});
    else {
      offline_warning_text_ = message;
      show_offline_warning_window_ = true;
    }
  };
  const auto deliver = [this](const std::string& id, const std::string& stream,
                              const char* bytes, size_t size) {
    PeerEventHandler::OnReceiveDataBuffer(bytes, size, id.data(), id.size(),
        stream.data(), stream.size(), peer_events_.get());
  };
  const auto remove_mirror = [this](const std::string& id) {
    if (peer_events_) peer_events_->ApplyConnectionStatus(MiniRtcConnectionClosed, id);
    std::lock_guard lock(local_host_state_mutex_);
    if (auto it = mirrored_controllers_.find(id); it != mirrored_controllers_.end()) {
      retired_mirrors_[id] = it->second;
      mirrored_controllers_.erase(it);
    }
    local_controller_info_.erase(id);
  };
  const auto ensure_mirror = [this, &remove_mirror](
      const std::string& id, uint64_t epoch, int64_t connected_at) {
    if (!UsesHostMirror(id) || config_center_->IsIpDirectOnly() || !peer_ || !peer_events_ ||
        !epoch || id.empty() || id.size() > 128) return false;
    uint64_t existing = 0;
    {
      std::lock_guard lock(local_host_state_mutex_);
      const auto found = mirrored_controllers_.find(id);
      if (found != mirrored_controllers_.end()) existing = found->second;
    }
    if (existing == epoch) return true;
    if (existing > epoch || (retired_mirrors_.contains(id) && retired_mirrors_.at(id) >= epoch)) return false;
    local_host_status_.controllers_dirty = true;
    if (existing) remove_mirror(id);
    // Reattaching the frontend to the same service admission must retain a
    // manual deletion's generation while that remote controller stays online.
    auto saved = detached_mirror_history_.extract(id);
    if (saved && saved.mapped().first == epoch &&
        saved.mapped().second.record.connected_at == connected_at &&
        saved.mapped().second.store == thumbnail_) {
      std::unique_lock lock(connection_status_mutex_);
      controller_history_[id] = std::move(saved.mapped().second);
    }
    {
      std::lock_guard lock(local_host_state_mutex_);
      mirrored_controllers_[id] = epoch;
    }
    peer_events_->ApplyConnectionStatus(MiniRtcConnectionConnected, id, connected_at);
    return true;
  };
  const auto generation = local_host_->Generation();
  auto incoming = local_host_->Receive();
  auto retry = std::exchange(deferred_relays_, {});
  if (!retry.empty()) {
    const auto reset = [](const Json& m) {
      const auto op = m.find("op");
      return op != m.end() && (*op == "bulk_failed" || *op == "detached" || *op == "attached");
    };
    if (generation != relay_generation_ || !local_host_->Connected() ||
        std::any_of(incoming.begin(), incoming.end(), reset)) retry.clear();
  }
  relay_generation_ = generation;
  // Retry through the same authorization and epoch checks. Only the blocked
  // peer's file stream waits. Audio, controls and other peers can still run.
  std::set<std::pair<std::string, std::string>> blocked;
  size_t deferred_bytes = 0;
  for (size_t i = 0; i < retry.size() + incoming.size(); ++i) {
    const bool retried = i < retry.size();
    auto& message = retried ? retry[i].packet : incoming[i - retry.size()];
    try {
      const auto op = message.at("op").get<std::string>();
      if (op == "attached" || op == "detached") {
        frontend_supports_endpoint_ = false;
        ResetEndpointRoutes();
      }
      if (HandleEndpointMessage(message)) continue;
      if (op == "bulk_failed") {
        // Both ends retire this data pipe. A new payload opens a fresh pipe,
        // while the control connection and established RTC peers stay live.
        if (managed_host_frontend_) {
          std::vector<std::string> affected;
          {
            std::lock_guard lock(local_host_state_mutex_);
            for (const auto& [id, epoch] : mirrored_controllers_) affected.push_back(id);
          }
          for (const auto& id : affected) {
            clipboard_.RevokeSessionFileOffers(id);
            transfers_.Cancel(peer_events_.get(), id);
            transfers_.Connected(peer_events_.get(), id);
            // Replay capabilities after cancelling this receiver's browser state.
            std::lock_guard lock(local_host_state_mutex_);
            local_controller_info_[id].erase("host_info");
          }
          local_host_status_.controllers_dirty = true;
        }
        continue;
      }
      if (op == "bulk_open") {
        local_host_->OpenDataPipe(message.value("attachment", uint64_t{0}));
        continue;
      }
      if (op == "attached" || op == "detached" || (unattended_host_ && op == "hello")) {
        if (op == "detached" && server_switching_ && device_operation_ != device_cli::Operation::Server &&
            (managed_host_frontend_ || server_switch_.request))
          FinishServerSwitch(SwitchState::Failed);
        local_host_status_.Reset();
        if (managed_host_frontend_) SyncManagedPower();
        local_host_profile_dirty_ = true;
      }
      if (unattended_host_) {
        if (op == "attached" || op == "hello" || op == "detached") {
          wake_.UseFrontendOffer(op == "hello" ? message : Json{});
          frontend_clipboard_sync_ = op == "hello" && message.value("clipboard_sync", false);
          local_gui_ready_ = op != "detached";
          // Wait for the frontend to report whether it already owns a LAN session.
          frontend_lan_controller_ = op == "attached" || (op == "hello" && message.value("lan_controller", false));
          if (op == "detached") {
            frontend_auto_display_off_ = false;
            frontend_preparing_display_off_ = false;
            std::string id;
            uint32_t request;
            {
              std::lock_guard lock(incoming_microphone_mutex_);
              id.swap(incoming_microphone_controller_);
              request = std::exchange(incoming_microphone_request_, 0);
            }
            if (request) SendMicrophoneStatus(id, {request, MicrophoneState::unavailable});
            SharedDxgiCursorState().SetExternalCursorHidden(false);
            devices_.SetNativeCursorPolicy(true, true);
            last_relayed_super_screen_revision_.reset();
            last_relayed_super_screen_state_ = SuperScreenState::off;
          }
          if (op == "hello") {
            frontend_auto_display_off_ = message.value("privacy_display_off", false) &&
                                         message.value("privacy_on_connect", false);
            devices_.SetNativeCursorPolicy(message.value("privacy_on_connect", true),
                message.value("privacy_requested", true));
          }
          if (op == "hello" && message.value("rtc_endpoint", 0) == kRtcEndpointVersion) {
            frontend_supports_endpoint_ = true;
            AnnounceEndpoint();
          }
          PublishLocalHostStatus();
          RefreshHostCapabilities();
          LOG_INFO("User-session frontend {}; RTC host remains running",
                   local_gui_ready_ ? "attached" : "detached");
          continue;
        }
        if (!local_gui_ready_) continue;
        if (op == "clipboard_sync") {
          const bool enabled = message.at("enabled").get<bool>();
          if (frontend_clipboard_sync_.exchange(enabled) != enabled)
            RefreshHostCapabilities();
          continue;
        }
        if (op == "lan_controller") {
          frontend_lan_controller_ = message.at("connected").get<bool>();
          continue;
        }
        if (op == "privacy_cursor") {
          frontend_preparing_display_off_ = message.value("preparing_display_off", false);
          if (message.contains("requested"))
            devices_.SetNativeCursorPolicy(host_cursor_default_, message.at("requested").get<bool>());
          const bool hidden = message.at("hidden").get<bool>();
          if (hidden != SharedDxgiCursorState().ExternalCursorHidden()) {
            SharedDxgiCursorState().SetExternalCursorHidden(hidden);
            LOG_INFO("Host cursor: user-session privacy cursor hidden={}", hidden);
          }
          continue;
        }
        if (op == "data" || op == "audio" || op == "disconnect") {
          const auto id = message.at("id").get<std::string>();
          if (!IsAuthorizedController(id)) continue;
          {
            std::lock_guard lock(local_host_state_mutex_);
            const auto found = local_controller_info_.find(id);
            if (found == local_controller_info_.end() || !found->second.contains("epoch") ||
                message.at("epoch") != found->second.at("epoch")) continue;
          }
          if (op == "disconnect") { CloseServerController(id); continue; }
          const auto& bytes = message.at("bytes").get_binary();
          const auto stream = message.at("stream").get<std::string>();
          if (bytes.empty()) continue;
          if (op == "audio") {
            if (stream != audio_label_ || bytes.size() > 65536) continue;
            WithController(id, [&](MiniRtcPeerPtr* peer, const std::string& wire) {
              MiniRtcAudioFrame frame{};
              frame.data = reinterpret_cast<const char*>(bytes.data());
              frame.size = bytes.size();
              frame.captured_timestamp = MiniRtcGetSystemTimeMicros(peer);
              return MiniRtcSendAudioFrameToPeer(peer, &frame, audio_label_.c_str(),
                                               wire.data(), wire.size());
            });
          } else if (stream == file_label_ || stream == file_feedback_label_ ||
                     stream == clipboard_label_ || stream == web_clipboard::kStream ||
                     stream == kClipboardFilesStream ||
                     stream == control_data_label_) {
            // Apply the persistent host's current disconnect policy to metadata
            // relayed from the frontend, including older frontend versions.
            if (stream == control_data_label_) {
              const std::string_view payload(reinterpret_cast<const char*>(bytes.data()), bytes.size());
              if (payload.find("\"host_info\"") != std::string_view::npos) {
                auto info = Json::parse(payload, nullptr, false);
                if (info.is_object() && info.value("type", Json{}) == static_cast<int>(ControlType::host_infomation) &&
                    info.contains("host_info") && info["host_info"].is_object()) {
                  SendHostInformation(id, std::move(info));
                  continue;
                }
              }
              if (payload.find("\"super_screen_status\"") != std::string_view::npos) {
                RemoteAction ss_action{};
                if (ss_action.from_json(std::string(payload)) &&
                    ss_action.type == ControlType::super_screen_status) {
                  const auto st = ss_action.super_screen_status.state;
                  const uint32_t rev = ss_action.super_screen_status.revision;
                  const bool changed =
                      !last_relayed_super_screen_revision_.has_value() ||
                      *last_relayed_super_screen_revision_ != rev ||
                      last_relayed_super_screen_state_ != st;
                  if (changed &&
                      (st == SuperScreenState::active ||
                       st == SuperScreenState::off ||
                       st == SuperScreenState::failed)) {
                    last_relayed_super_screen_revision_ = rev;
                    last_relayed_super_screen_state_ = st;
                    next_display_resolution_poll_ = 0;
                    devices_.SyncDisplayInfo();
                    if (st == SuperScreenState::active) {
                      int target_slot = -1;
                      if (ss_action.super_screen_status.physical_displays_off) {
                        target_slot = 0;
                      } else if (!ss_action.super_screen_status
                                      .virtual_display_name.empty()) {
                        const auto displays = devices_.host_display_list();
                        for (size_t i = 0; i < displays.size(); ++i) {
                          if (displays[i].right > displays[i].left &&
                              displays[i].bottom > displays[i].top &&
                              SameDisplayDeviceName(
                                  displays[i].name,
                                  ss_action.super_screen_status
                                      .virtual_display_name)) {
                            target_slot = static_cast<int>(i);
                            break;
                          }
                        }
                      }
                      if (target_slot >= 0) {
                        devices_.SwitchDisplay(id, target_slot);
                      }
                    }
                    AnnounceHostCapabilities(id);
                  }
                }
              }
            }
            // Forward PCM only after the user-session GUI opened its virtual cable.
            if (stream == control_data_label_ && bytes.size() <= 512) {
              const std::string_view payload(reinterpret_cast<const char*>(bytes.data()), bytes.size());
              if (payload.find("\"microphone\"") != std::string_view::npos) {
                RemoteAction status{};
                if (status.from_json(std::string(payload)) && status.type == ControlType::microphone_status) {
                  std::lock_guard lock(incoming_microphone_mutex_);
                  if (status.microphone.state == MicrophoneState::ready) {
                    incoming_microphone_controller_ = id;
                    incoming_microphone_request_ = status.microphone.request_id;
                  } else if (id == incoming_microphone_controller_ &&
                             incoming_microphone_request_ == status.microphone.request_id) {
                    incoming_microphone_controller_.clear();
                    incoming_microphone_request_ = 0;
                  }
                }
              }
            }
            const auto* data = reinterpret_cast<const char*>(bytes.data());
            const bool file = IsFilePayload(stream, data, bytes.size());
            const bool waiting = file && !blocked.empty() && blocked.contains({id, stream});
            const bool expired = retried && GetTickCount64() >= retry[i].expires;
            const int result = waiting || expired ? MiniRtcSendWouldBlock
                : SendControllerData(id, data, bytes.size(), stream.c_str());
            if (file && result == MiniRtcSendWouldBlock) {
              blocked.emplace(id, stream);
              const auto now = GetTickCount64();
              const auto expires = retried ? retry[i].expires : now + 1000;
              if (now < expires && deferred_bytes + bytes.size() <= 8 * 1024 * 1024 &&
                  deferred_relays_.size() < 1024) {
                deferred_bytes += bytes.size();
                if (!retried) {
                  Json packet{{"op", "data"}, {"id", id}, {"epoch", message.at("epoch")}, {"stream", stream}};
                  packet["bytes"] = std::move(message.at("bytes"));
                  message = std::move(packet);
                }
                deferred_relays_.push_back({std::move(message), expires});
                continue;
              }
            }
            if (result != 0) {
              if (auto failure = RelayFailure(stream, data, bytes.size())) {
                const auto& [label, response] = *failure;
                local_host_->Send({{"op","relay_failure"},{"id",id},{"epoch",message.at("epoch")},
                    {"stream",label},{"bytes",Json::binary(std::vector<uint8_t>(response.begin(),response.end()))}});
              }
            }
          }
        } else if (op == "power_signal") {
          // GUI frames can only travel out to the registration server. Never
          // feed an IPC request to the local privileged command handler.
          const auto [epoch, channel] = power_.Registration();
          if (!power_endpoint_ || !trusted_devices_ || !local_gui_ready_ ||
              !local_host_->Connected() || generation != local_host_->Generation() ||
              !IdConnectionsAllowed() ||
              !signal_connected_ || !HasRegistration() || server_switching_ ||
              message.at("epoch") != epoch || !power::Hex(channel)) continue;
          const auto& text = message.at("message").get_ref<const std::string&>();
          const auto frame = power::Parse(text);
          if (power::ToSignalServer(frame, channel, client_id_, trusted_devices_->PublicKey()))
            SendRegistrationMessage(text.data(), text.size());
        } else if (op == "signal") {
          const auto text = message.at("message").get<std::string>();
          const auto request = Json::parse(text, nullptr, false);
          const auto type = request.is_object() ? request.value("type", Json{}) : Json{};
          // Authentication, credential changes and connection ownership stay
          // exclusively in the persistent host's own signaling exchange.
          if (IdConnectionsAllowed() && HasRegistration() &&
              (type == "recent_connections_presence" || type == "announcements_list" || type == "device_invite" ||
               type == "wake_routes" || type == "wake_device" || type == "wake_device_result"))
            SendRegistrationMessage(text.data(), text.size());
        } else if (op == "password") {
          if (!IdConnectionsAllowed()) continue;
          if (!RequestPasswordChange(message.at("password").get<std::string>()))
            error("Invalid host password");
        } else if (op == "ip_policy") {
          const bool only = message.at("only").get<bool>();
          const auto request = message.at("request").get<uint64_t>();
          const auto enable_ip = message.contains("enable_ip")
              ? std::optional(message.at("enable_ip").get<bool>()) : std::nullopt;
          std::string diagnostic;
          if (server_switching_) {
            SendLocalHostCommand({{"op", "ip_policy_rejected"}, {"request", request}});
            continue;
          }
          if (config_center_->IsIpDirectOnly() != only ||
              (enable_ip && *enable_ip != config_center_->IsIpDirectEnabled())) {
            // Restart reads this SYSTEM-owned snapshot, not the GUI cache or
            // the host's materialized config.ini. Persist before disabling or
            // allowing signaling and never let a queued config overwrite it.
            if (!shared_identity_->Publish(config_center_->ExportSharedHostConfig(only, enable_ip),
                                           diagnostic)) {
              LOG_ERROR("Cannot save the host IP policy: {}", diagnostic);
              if (!local_host_->Send({{"op", "ip_policy_rejected"}, {"request", request}}))
                local_host_->Reconnect();
              continue;
            }
            config_center_->UsePersistedHostIpPolicy(only, enable_ip);
            if (only) StopIdConnections();
            local_host_profile_dirty_ = true;
          }
          PublishLocalHostStatus();
        } else if (op == "switch_server") {
          const auto request = message.at("request").get<uint64_t>();
          const auto host = message.at("host").get<std::string>();
          const int port = message.at("port").get<int>();
          const auto target = host.empty() && !port ? std::optional<SignalServer>(SignalServer{})
                                                   : SignalServer::Parse(host, port);
          const int action = message.at("action").get<int>();
          const auto key = config_center_->ActiveServer().Key();
          if (server_switching_ || !request || !target || key != message.at("from").get<std::string>() ||
              action < 0 || action > static_cast<int>(SwitchAction::Register)) {
            SendLocalHostCommand({{"op", "switch_result"}, {"request", request},
                {"key", key}, {"state", static_cast<int>(SwitchState::Busy)}});
          } else {
            SwitchServer(*target, static_cast<SwitchAction>(action), message.value("expected", ""), request);
          }
        } else if (op == "cancel_switch") {
          if (server_switching_ && device_operation_ != device_cli::Operation::Server &&
              server_switch_.request == message.at("request").get<uint64_t>())
            CancelServerSwitch();
        } else if (op == "config") {
          const auto previous = config_center_->ExportSharedHostConfig();
          const auto server = GetSignalingRoute(*config_center_);
          const bool apply_lan = !message.value("keep_lan_policy", false);
          bool ok = !server_switching_ && config_center_->ApplySharedHostConfig(message.at("config"), nullptr, false, apply_lan, false) == 0;
          const bool reconnect = server != GetSignalingRoute(*config_center_);
          if (ok && reconnect && HasActiveSession()) {
            config_center_->ApplySharedHostConfig(previous, nullptr, false, true);
            ok = false;
          }
          if (ok) {
            frontend_auto_display_off_ = message.value("privacy_display_off", false) &&
                                         message.value("privacy_on_connect", false);
            devices_.SetNativeCursorPolicy(message.value("privacy_on_connect", true),
                                           host_cursor_preference_);
            ok = PublishSharedIdentity(true);
            if (ok) {
              ApplySettingsFromConfig(reconnect);
              TickControllerTrust();
            } else {
              config_center_->ApplySharedHostConfig(previous, nullptr, false, true);
            }
          }
          if (!local_host_->Send({{"op", "config_result"}, {"ok", ok},
                                  {"request", message.at("request")}})) {
            LOG_WARN("Cannot acknowledge host settings; reconnecting local frontend");
            local_host_->Reconnect();
          }
          if (!ok) error("Could not apply host settings while a connection is active");
        } else if (op == "connection_settings") {
          const auto turn = message.at("turn").get<int>();
          const int codec = message.value("codec", message.value("av1", false) ? 1 : 0);
          if (HasRegistration() && MiniRtcIsValidTurnMode(turn) && codec >= 0 &&
              codec <= static_cast<int>(MiniRtcVideoCodecH264Only)) {
            MiniRtcConnectionParams params{};
            params.video_codec = static_cast<MiniRtcVideoCodec>(codec);
            params.hardware_acceleration = message.value("hardware_acceleration", true);
            params.turn_mode = static_cast<MiniRtcTurnMode>(turn);
            params.desktop_encoding_mode = config_center_->GetDesktopEncodingMode();
            if (message.contains("disable_desktop_realtime_rate_control")) {
              params.desktop_encoding_mode = message.at("disable_desktop_realtime_rate_control").get<bool>()
                  ? MiniRtcDesktopEncodingModeEncoderDefault : MiniRtcDesktopEncodingModeLowLoad;
            }
            if (!ApplyConnectionParams(params))
              LOG_WARN("Could not update host connection settings");
          }
        } else if (op == "reconnect" || op == "register_device") {
          const bool register_device = op == "register_device";
          const bool target_matches = !register_device ||
              (message.at("device") == std::string(client_id_) &&
               message.at("server") == config_center_->GetSignalServerHost() &&
               message.at("port") == config_center_->GetSignalServerPort());
          const bool accepted = target_matches && !HasActiveSession() &&
                                ForceSignalReconnect(register_device) == 0;
          if (message.contains("request")) {
            local_host_->Send({{"op", "reconnect_result"}, {"request", message.at("request")},
                               {"ok", accepted}});
          } else if (!accepted) {
            error("Cannot reconnect host signaling during an active session or while the peer is unavailable");
          }
          LOG_INFO("Host signaling reconnect request accepted={}", accepted);
          PublishLocalHostStatus();
        } else if (op == "trust_add" || op == "trust_remove") {
          const auto result = op == "trust_add" ? AddTrustedDevice(ReadDevice(message))
                                                : RemoveTrustedDevice(message.at("key"));
          const bool ok = result == TrustUpdateResult::Saved || result == TrustUpdateResult::Existing;
          if (message.contains("request")) {
            // The control pipe preserves order. Apply the authoritative list
            // in the frontend before reporting a successful write.
            const bool sync_failed = result == TrustUpdateResult::SyncError;
            if (ok || sync_failed) PublishLocalHostStatus();
            if (!local_host_->Send({{"op", "trust_result"}, {"request", message.at("request")},
                                    {"ok", ok}, {"existing", result == TrustUpdateResult::Existing},
                                    {"sync_failed", sync_failed}},
                                   generation)) {
              LOG_WARN("Cannot acknowledge trusted device update");
            }
          } else if (!ok) {
            error(op == "trust_add" ? "Could not add trusted device" : "Could not remove trusted device");
          }
        }
        continue;
      }

      if (op == "attached" || op == "detached") {
        if (host_ip_policy_.Detach())
          error(localization::ip_only_host_unconfirmed[localization_language_index_]);
        host_ip_policy_deadline_ = 0;
        if (host_presence_worker_) host_presence_worker_->Reset();
        service_host_online_.reset();
        service_host_in_other_session_ = false;
        next_host_presence_query_ = 0;
        local_status_deadline_ = op == "attached" ? GetTickCount64() + 15000 : 0;
        SharedDxgiCursorState().SetExternalControllerAvailable(op == "attached");
        local_config_sent_ = false;
        reported_clipboard_sync_.reset();
        local_cursor_hidden_sent_.reset();
        local_cursor_request_sent_.reset();
        local_display_off_pending_sent_.reset();
        local_cursor_policy_ready_ = false;
      }
      if (op == "attached") {
        LOG_INFO("GUI connected to the persistent host channel");
        SendLocalHostHello();
        if (local_reconnect_on_attach_ && GetTickCount64() < local_reconnect_deadline_)
          local_reconnect_on_attach_ = !local_host_->Send(
              {{"op", "reconnect"}, {"request", local_reconnect_request_}});
      } else if (op == "detached") {
        SharedDxgiCursorState().SetExternalCursorHidden(false);
        signal_connected_ = false;
        device_presence_cache_.SetSignalConnected(false);
        signal_status_ = MiniRtcSignalReconnecting;
        std::map<std::string, uint64_t> mirrors;
        {
          std::lock_guard lock(local_host_state_mutex_);
          mirrors = mirrored_controllers_;
        }
        for (const auto& [id, epoch] : mirrors) {
          {
            std::unique_lock lock(connection_status_mutex_);
            auto history = controller_history_.extract(id);
            if (history && history.mapped().store)
              detached_mirror_history_[id] = {epoch, std::move(history.mapped())};
          }
          remove_mirror(id);
        }
        retired_mirrors_.clear();  // The replacement host has its own epoch sequence.
        privacy_.Disconnected();
        StopSuperScreen();
      } else if (op == "switch_result" && server_switching_ && server_switch_.sent &&
                 message.at("request") == server_switch_.request) {
        const int state = message.at("state").get<int>();
        const bool matches = message.at("key").get<std::string>() == config_center_->ActiveServer().Key();
        if (!matches || state < 0 || state == static_cast<int>(SwitchState::Connecting) ||
            state > static_cast<int>(SwitchState::Recovery)) {
          FinishServerSwitch(SwitchState::Failed);
        } else {
          server_switch_.expected_id = message.value("expected", "");
          FinishServerSwitch(static_cast<SwitchState>(state));
        }
      } else if (op == "status" && peer_ && local_host_->Connected()) {
        // Retain omitted fields across heartbeats, including while a local
        // settings request is pending. Detach/attach clears this snapshot.
        if (message.value("registration", uint64_t{}) <
            local_host_status_.values.value("registration", uint64_t{})) continue;
        local_host_status_.Merge(message);
        const auto& status = local_host_status_.values;
        privacy_.NoteHostDisplayOffFrame(status.value("privacy_virtual_frame", uint64_t{0}));
        // Apply before mirroring Connected/resuming privacy. The GUI then
        // reuses this owner instead of launching another cursor hider.
        SharedDxgiCursorState().SetExternalCursorHidden(status.value("cursor_owned", false));
        if (message.contains("ip_direct_only")) {
          const auto& policy = message.at("ip_direct_only");
          // A null report means SYSTEM has committed IP-only and is draining peers.
          const std::optional<bool> stopped = policy.is_null()
              ? std::nullopt : std::optional(policy.get<bool>());
          const bool only = stopped.value_or(true);
          const bool was_only = config_center_->IsIpDirectOnly();
          const auto reported_ip = status.contains("ip_direct_enabled")
              ? std::optional(status.at("ip_direct_enabled").get<bool>()) : std::nullopt;
          host_ip_policy_.Report(stopped, status.value("ip_cleanup_failed", false), reported_ip);
          if (!host_ip_policy_.Pending()) host_ip_policy_deadline_ = 0;
          std::optional<bool> enable_ip;
          if (reconcile_host_lan_policy_ && !host_ip_policy_.Pending())
            enable_ip = reported_ip;
          const bool was_ip_enabled = config_center_->IsIpDirectEnabled();
          if (config_center_->MirrorHostIpPolicy(only, enable_ip) == 0) {
            if (enable_ip) reconcile_host_lan_policy_ = false;
          } else if (was_only != only) {
            LOG_WARN("Could not mirror the Windows host IP policy locally; will retry");
          }
          if (only && !was_only) StopIdConnections();
          if (was_only != only || was_ip_enabled != config_center_->IsIpDirectEnabled())
            ApplySettingsFromConfig(false);
        }
        const bool online = IdConnectionsAllowed() && status.at("online").get<bool>();
        local_status_deadline_ = GetTickCount64() + 15000;
        if (online && !signal_connected_) need_to_send_recent_connections_ = true;
        signal_connected_ = online;
        device_presence_cache_.SetSignalConnected(online);
        signal_status_ = online ? MiniRtcSignalConnected : MiniRtcSignalReconnecting;
        if (!online && status.value("tls_error", false)) signal_status_ = MiniRtcSignalTlsCertError;
        if (!online && IdConnectionsAllowed() && status.value("server_restarting", false))
          signal_status_ = MiniRtcSignalServerRestarting;
        if (pending_local_config_.is_null()) {
          if (local_host_status_.config_dirty) {
            const auto& config = status.at("config").get_ref<const std::string&>();
            const bool changed = config != config_center_->ExportSharedHostConfig();
            if (!changed || config_center_->ApplySharedHostConfig(config) == 0) {
              local_host_status_.config_dirty = false;
              if (changed) ApplySettingsFromConfig(false);
            }
          }
          if (!local_host_status_.config_dirty && local_host_status_.identity_dirty &&
              status.value("server_key", config_center_->ActiveServer().Key()) ==
                  config_center_->ActiveServer().Key()) {
            // ApplyHostIdentity may activate the identity before a disk write
            // fails. Retry persistence even if ActiveIdentity already matches.
            const auto& identity = status.at("identity").get_ref<const std::string&>();
            if (identity.empty()) HideDeviceIdentity();
            local_host_status_.identity_dirty = !identity.empty() &&
                !settings_.ApplyHostIdentity(identity, status.at("self_hosted"));
          }
        }
        {
          std::lock_guard lock(password_change_mutex_);
          password_change_pending_ = status.at("password_pending");
          credential_recovery_in_progress_ = false;
          credential_recovery_attempt_pending_ = false;
        }
        if (local_host_status_.controllers_dirty) {
          bool applied = true;
          const auto& controllers = status.at("controllers");
          if (!controllers.empty() && std::all_of(controllers.begin(), controllers.end(),
                  [](const auto& info) { return info.contains("host_info"); }))
            local_cursor_policy_ready_ = true;
          std::vector<std::string> removed;
          {
            std::lock_guard lock(local_host_state_mutex_);
            for (const auto& [id, _] : mirrored_controllers_)
              if (!controllers.contains(id)) removed.push_back(id);
          }
          for (const auto& id : removed) remove_mirror(id);
          for (const auto& [id, info] : controllers.items()) {
            if (!ensure_mirror(id, info.at("epoch"), info.value("connected_at", int64_t{0}))) {
              applied = false;
              continue;
            }
            const auto audio = info.find("legacy_audio");
            if (audio != info.end() && audio->is_boolean())
              preview_subscriptions_.RestoreLegacyAudio(id, audio->get<bool>());
            if (info.contains("verified")) {
              std::lock_guard lock(controller_trust_mutex_);
              auto& trust = controller_trust_[id];
              trust.events = peer_events_.get();
              trust.verified = ReadDevice(info.at("verified"));
            }
            for (const char* field : {"host_info", "preview"}) {
              if (!info.contains(field)) continue;
              bool changed = false;
              {
                std::lock_guard lock(local_host_state_mutex_);
                auto& previous = local_controller_info_[id][field];
                changed = previous != info.at(field);
                previous = info.at(field);
              }
              if (changed) {
                const auto data = info.at(field).dump();
                deliver(id, control_data_label_, data.data(), data.size());
              }
            }
          }
          local_host_status_.controllers_dirty = !applied;
          if (applied) detached_mirror_history_.clear();
        }
        if (trusted_devices_ && local_host_status_.trusted_dirty) {
          std::vector<TrustedDevices::Device> current;
          for (const auto& item : status.at("trusted")) current.push_back(ReadDevice(item));
          try {
            trusted_devices_->Replace(current);
            local_host_status_.trusted_dirty = false;
          } catch (const std::exception& failure) {
            // Heartbeats retry dirty sections. Log once per incoming snapshot.
            if (message.contains("trusted"))
              LOG_ERROR("Cannot save the host trusted device list: {}", failure.what());
          }
        }
        SyncManagedPower();
      } else if (op == "power_signal") {
        if (ManagedPowerReady() && signal_connected_ && generation == power_pipe_generation_ &&
            power::Hex(power_host_channel_) && message.at("epoch") == power_host_epoch_)
          power_.Receive(power::Parse(message.at("message").get_ref<const std::string&>()));
      } else if (op == "microphone_pcm") {
        const auto id = message.at("id").get<std::string>();
        {
          std::lock_guard lock(local_host_state_mutex_);
          const auto it = mirrored_controllers_.find(id);
          if (it == mirrored_controllers_.end() || it->second != message.at("epoch")) continue;
        }
        const auto request = message.at("request_id").get<uint32_t>();
        if (!request || GetTickCount64() - message.at("tick").get<uint64_t>() > 250) continue;
        const auto& data = message.at("bytes").get_binary();
        ReceiveMicrophoneAudio(id, peer_events_.get(), reinterpret_cast<const char*>(data.data()),
                               data.size(), request);
      } else if (op == "relay_failure") {
        const auto id = message.at("id").get<std::string>();
        {
          std::lock_guard lock(local_host_state_mutex_);
          const auto found = mirrored_controllers_.find(id);
          if (found == mirrored_controllers_.end() || found->second != message.at("epoch")) continue;
        }
        const auto& bytes = message.at("bytes").get_binary();
        deliver(id, message.at("stream"), reinterpret_cast<const char*>(bytes.data()), bytes.size());
      } else if (op == "data") {
        const auto id = message.at("id").get<std::string>();
        if (!ensure_mirror(id, message.at("epoch"), message.value("connected_at", int64_t{0}))) continue;
        const auto stream = message.at("stream").get<std::string>();
        const auto& data = message.at("bytes").get_binary();
        deliver(id, stream, reinterpret_cast<const char*>(data.data()), data.size());
      } else if (op == "signal" && peer_events_) {
        const auto data = message.at("message").get<std::string>();
        PeerEventHandler::OnSignalMessage(data.data(), data.size(), peer_events_.get());
      } else if (op == "reconnect_result") {
        if (local_reconnect_deadline_ && message.at("request") == local_reconnect_request_) {
          local_reconnect_deadline_ = 0;
          if (!message.at("ok").get<bool>())
            error(localization::host_reconnect_failed[localization_language_index_]);
        }
      } else if (op == "ip_policy_rejected") {
        if (host_ip_policy_.Reject(message.at("request").get<uint64_t>())) {
          reconcile_host_lan_policy_ = false;
          host_ip_policy_deadline_ = 0;
          error(localization::ip_only_save_failed[localization_language_index_]);
        }
      } else if (op == "trust_result") {
        if (!host_trust_update_ || !generation || host_trust_update_->generation != generation ||
            !local_host_->Connected() || local_host_->Generation() != generation ||
            host_trust_update_->command.at("request") != message.at("request")) continue;
        const auto& command = host_trust_update_->command;
        if (message.value("sync_failed", false)) {
          FinishHostTrustUpdate(TrustUpdateResult::SyncError);
        } else if (!message.value("ok", false)) {
          FinishHostTrustUpdate(TrustUpdateResult::StorageError);
        } else if (!trusted_devices_ || local_host_status_.trusted_dirty) {
          FinishHostTrustUpdate(TrustUpdateResult::SyncError);
        } else if (trusted_devices_->Contains(command.at("key")) != (command.at("op") == "trust_add")) {
          FinishHostTrustUpdate(TrustUpdateResult::Unconfirmed);
        } else {
          FinishHostTrustUpdate(message.value("existing", false)
              ? TrustUpdateResult::Existing : TrustUpdateResult::Saved);
        }
      } else if (op == "config_result") {
        if (!pending_local_config_.is_null() && message.at("request") == pending_local_config_.at("request")) {
          const bool accepted = message.value("ok", false);
          pending_local_config_ = Json{};
          local_host_status_.config_dirty = local_host_status_.identity_dirty = true;
          if (!accepted && server_switching_ && !server_switch_.sent)
            FinishServerSwitch(SwitchState::Storage);
          FinishHostProxySave(message.at("request").get<uint64_t>(), accepted);
          if (!accepted)
            error(localization::Literal("保存失败，请重试", localization_language_index_));
        }
      } else if (op == "error") {
        error(message.at("message"));
      }
    } catch (const std::exception&) {
      LOG_WARN("Ignored malformed local host message");
    }
  }
  UpdateEndpointReadiness();
  if (managed_host_frontend_ && local_host_->Connected()) {
    const bool clipboard_sync = clipboard_.SyncEnabled();
    if (reported_clipboard_sync_ != clipboard_sync &&
        local_host_->Send({{"op", "clipboard_sync"}, {"enabled", clipboard_sync}}))
      reported_clipboard_sync_ = clipboard_sync;
    bool has_lan_controller;
    {
      std::shared_lock lock(remote_sessions_mutex_);
      has_lan_controller = !lan_controllers_.empty();
    }
    if (reported_lan_controller_ != has_lan_controller &&
        local_host_->Send({{"op", "lan_controller"}, {"connected", has_lan_controller}}))
      reported_lan_controller_ = has_lan_controller;
  }
  if (managed_host_frontend_ && !pending_local_config_.is_null() && !local_config_sent_)
    local_config_sent_ = local_host_->Send(pending_local_config_);
  if (managed_host_frontend_) {
    const auto now = GetTickCount64();
    if (!local_host_->Connected()) PollHostPresence(now);
    if (host_ip_policy_deadline_ && now >= host_ip_policy_deadline_) {
      host_ip_policy_deadline_ = 0;
      host_ip_policy_.Detach();
      error(localization::ip_only_host_unconfirmed[localization_language_index_]);
      local_host_->Reconnect();
    }
    if (local_status_deadline_ && now >= local_status_deadline_) {
      local_status_deadline_ = 0;
      LOG_WARN("Persistent host status timed out; reattaching the user frontend");
      local_host_->Reconnect();
    }
    if (local_reconnect_deadline_ && service_host_in_other_session_) {
      // The service may have restarted in another session while this retry
      // was waiting to attach. Discard the queued command for the old pipe.
      local_reconnect_deadline_ = 0;
      local_reconnect_on_attach_ = false;
      if (!service_host_online_.value_or(false))
        error(localization::host_other_session[localization_language_index_]);
    } else if (local_reconnect_deadline_ && now >= local_reconnect_deadline_) {
      local_reconnect_deadline_ = 0;
      local_reconnect_on_attach_ = false;
      if (!signal_connected_) error(localization::host_reconnect_timeout[localization_language_index_]);
    }
    // Report only the GUI's own helper and privacy intent. Echoing a borrowed
    // host owner back as GUI-owned would create a feedback loop on release.
    const bool hidden = SharedDxgiCursorState().LocalPrivacyCursorHidden();
    const bool requested = privacy_.Requested();
    const bool preparing_display_off = privacy_.PreparingDisplayOff();
    if (requested || !config_center_->IsEnablePrivacyScreen()) local_cursor_policy_ready_ = true;
    if (local_cursor_hidden_sent_ != hidden || local_display_off_pending_sent_ != preparing_display_off ||
        (local_cursor_policy_ready_ && local_cursor_request_sent_ != requested)) {
      Json command{{"op", "privacy_cursor"}, {"hidden", hidden}};
      command["preparing_display_off"] = preparing_display_off;
      if (local_cursor_policy_ready_) command["requested"] = requested;
      if (local_host_->Send(command)) {
        local_cursor_hidden_sent_ = hidden;
        local_display_off_pending_sent_ = preparing_display_off;
        if (local_cursor_policy_ready_) local_cursor_request_sent_ = requested;
      }
    }
  }
  if (unattended_host_ && GetTickCount64() >= next_local_host_status_) {
    next_local_host_status_ = GetTickCount64() + 250;
    PublishLocalHostStatus();
    if (show_offline_warning_window_) {
      error(offline_warning_text_);
      show_offline_warning_window_ = false;
    }
  }
}
}  // namespace crossdesk
