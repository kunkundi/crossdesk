#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <system_audio_stream.h>
#include <thread>
#include <utility>
#include <vector>

#include "localization.h"
#include "platform/video_renderer.h"
#include "rd_log.h"
#include "rendering/video_frame_diagnostics.h"
#include "screen_lock.h"
#include "runtime/device_presence_request.h"
#include "runtime/gui_runtime.h"
#if defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/x11_session.h"
#endif
#ifdef _WIN32
#include "service_host.h"
#include "platform/windows/gui/application/device_registration.h"
#include "platform/windows/privacy/privacy_display_off.h"
#include "platform/windows/service/interactive_desktop.h"
#endif

namespace crossdesk {

namespace {
constexpr auto kPresenceProbeTimeout = std::chrono::seconds(5);
constexpr auto kPresenceRefreshInterval = std::chrono::seconds(30);
constexpr auto kPresenceRetryInterval = std::chrono::seconds(1);
constexpr auto kSignalRetryInterval = std::chrono::minutes(2);
}  // namespace

bool GuiRuntime::HasRegistration() const {
#ifdef _WIN32
  if (unattended_host_) return bool(registration_.load());
#endif
  return peer_ != nullptr;
}

int GuiRuntime::SendRegistrationMessage(const char* data, size_t size) {
#ifdef _WIN32
  if (unattended_host_) {
    const auto registration = registration_.load();
    return registration ? registration->Send(data, size) : -1;
  }
#endif
  return PeerSendSignalMessage(peer_, data, size);
}

bool GuiRuntime::IdConnectionsAllowed() const {
  const bool saved = config_center_->IsIpDirectOnly();
#ifdef _WIN32
  if (managed_host_frontend_) return !host_ip_policy_.BlocksIdViewer(saved);
#endif
  return !saved;
}

std::shared_future<void> GuiRuntime::QueueIdPeerClose(MiniRtcPeerPtr* peer,
    std::shared_ptr<PeerEventHandler> events, std::string transmission_id) {
  auto destroy = [peer, events = std::move(events), id = transmission_id,
                  local = IsLocalPeer(peer)]() mutable {
    if (events) events->Deactivate();
    if (!local) MiniRtcLeaveConnection(peer, id.c_str());
    UnbindLocalPeer(peer);
    MiniRtcDestroyPeer(&peer);
  };
  return QueueIdClose(std::move(destroy), std::move(transmission_id));
}

std::shared_future<void> GuiRuntime::QueueIdClose(std::function<void()> destroy, std::string transmission_id) {
  auto completion = session_cleanup_queue_.PostTask(destroy).share();
  id_peer_closes_.push_back({std::move(transmission_id), std::move(destroy), completion});
  return completion;
}

GuiRuntime::IdPeerClose* GuiRuntime::FindIdPeerClose(const std::string& id) {
  const auto it = std::find_if(id_peer_closes_.begin(), id_peer_closes_.end(),
      [&](const IdPeerClose& close) { return close.transmission_id == id; });
  return it == id_peer_closes_.end() ? nullptr : &*it;
}

void GuiRuntime::PollIdPeerCloses() {
  for (auto it = id_peer_closes_.begin(); it != id_peer_closes_.end();) {
    if (it->completion.valid() &&
        it->completion.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      try {
        it->completion.get();
        it = id_peer_closes_.erase(it);
        continue;
      } catch (const std::exception& error) {
        LOG_ERROR("ID peer teardown failed: {}", error.what());
        it->completion = {};
      }
    }
    ++it;
  }
}

void GuiRuntime::RetryFailedIdPeerCloses() {
  PollIdPeerCloses();
  for (auto& close : id_peer_closes_)
    if (!close.completion.valid())
      close.completion = session_cleanup_queue_.PostTask(close.destroy).share();
}

bool GuiRuntime::IdPeerCleanupFailed() const {
  return std::any_of(id_peer_closes_.begin(), id_peer_closes_.end(),
      [](const IdPeerClose& close) { return !close.completion.valid(); });
}

bool GuiRuntime::IdConnectionsStopped() const {
  return config_center_->IsIpDirectOnly() && (managed_host_frontend_ || !HasRegistration()) &&
         id_peer_closes_.empty();
}

bool GuiRuntime::HasActiveSession() {
#if defined(__linux__) && !defined(__OHOS__)
  if (x11_desktop_) return true;
#endif
#ifdef _WIN32
  if (has_endpoint_routes_ || id_router_.HasSessions()) return true;
#endif
  if (lan_ && !lan_->Quiescent()) return true;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    if (std::any_of(remote_sessions_.begin(), remote_sessions_.end(), [](const auto& entry) {
          return entry.second->was_connected_ && !entry.second->closing_;
        })) return true;
  }
  std::shared_lock lock(connection_status_mutex_);
  return std::any_of(connection_status_.begin(), connection_status_.end(),
                     [](const auto& entry) {
                       return entry.second == MiniRtcConnectionConnecting ||
                              entry.second == MiniRtcConnectionConnected;
                     });
}

void GuiRuntime::InitializeViewerPreferences(RemoteSession& session, std::string device) {
  session.device_preference_key_ = std::move(device);
  if (session.FilesOnly()) {
    session.clipboard_sync_enabled_ = false;
    return;
  }
  session.clipboard_sync_enabled_ =
      config_center_->IsDeviceClipboardSyncEnabled(session.device_preference_key_);
  // Apply mute before the first audio subscription. DeskHub starts muted independently.
  if (!session.wall_managed_)
    session.audio_capture_button_pressed_ =
        remote_display_settings_.GetToolbarPreferences(session.device_preference_key_).audio;
}

void GuiRuntime::SaveToolbarPreference(RemoteSession& session,
                                       bool ToolbarPreferences::*setting, bool enabled) {
  if (!remote_display_settings_.RememberToolbarSetting(session.device_preference_key_, setting, enabled)) {
    session.toolbar_save_failed_ = true;
    LOG_WARN("Could not save remote toolbar preference");
  }
}

void GuiRuntime::MuteRemoteAudio(const std::shared_ptr<RemoteSession>& props) {
  if (!props) return;
  std::lock_guard delivery_lock(audio_delivery_mutex_);
  props->audio_capture_button_pressed_ = false;
  props->audio_allowed_ = false;
  devices_.ClearAudio(props->remote_id_);
  // Capable peers stop sending to this controller on the next subscription;
  // old peers remain muted by the local receive gate above.
  props->preview_needs_sync_ = true;
}

void GuiRuntime::UnmuteRemoteAudio(const std::shared_ptr<RemoteSession>& props) {
  if (!props || props->closing_) return;
  props->audio_capture_button_pressed_ = true;
  props->preview_needs_sync_ = true;
  // Also resume capture on old peers, or after a legacy controller stopped it.
  RemoteAction action{};
  action.type = ControlType::audio_capture;
  action.a = true;
  const auto message = action.to_json();
  MiniRtcSendReliableDataFrame(props->peer_, message.data(), message.size(),
                        props->control_data_label_.c_str());
}

#ifdef _WIN32
void GuiRuntime::CloseDetachedPresence() {
  detached_presence_retry_ = {};
  if (!detached_presence_) return;
  auto events = std::move(detached_presence_);
  // Drain only these short signaling callbacks before the host can take the
  // cache back. Socket teardown stays off the GUI thread.
  events->Deactivate();
  device_presence_cache_.SetSignalConnected(false);
  need_to_send_recent_connections_ = true;
  QueueIdClose([events] { MiniRtcDestroyPeer(&events->bound_peer_); }, events->presence_id_);
}

void GuiRuntime::UpdateDetachedPresence(bool other_session_online) {
  if (!other_session_online || !DetachedHostFrontend() || !IdConnectionsAllowed() ||
      !HasRegistration() || server_switching_ || !trusted_devices_ || !client_id_[0] ||
      (recent_connection_ids_.empty() && gallery_presence_ids_.empty())) {
    CloseDetachedPresence();
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (detached_presence_) {
    if (!detached_presence_->CurrentRegistration() ||
        detached_presence_->presence_id_.compare(2, std::string::npos, client_id_) != 0) {
      CloseDetachedPresence();
    } else if (detached_presence_->presence_connected_) {
      detached_presence_retry_ = now + kSignalRetryInterval;
      return;
    } else if (now >= detached_presence_retry_) {
      // MiniRTC owns transport retries. Recover a terminal login or stalled setup.
      CloseDetachedPresence();
    } else {
      return;
    }
  }
  if (now < detached_presence_retry_ || !peer_events_->CurrentRegistration()) return;
  const auto id = "C-" + std::string(client_id_);
  if (FindIdPeerClose(id)) return;

  // Use the same authenticated controller identity as outbound ID sessions.
  // No media, incoming sessions, host commands or second device login.
  auto events = std::make_shared<PeerEventHandler>(*this);
  events->BindRegistration(config_center_->ActiveServer().Key(), registration_generation_.load());
  events->presence_id_ = id;
  MiniRtcParams params{};
  std::memcpy(params.signal_server_ip, params_.signal_server_ip, sizeof(params.signal_server_ip));
  params.signal_server_port = params_.signal_server_port;
  params.user_id = events->presence_id_.c_str();
  params.user_data = events.get();
  params.on_signal_exchange = PeerEventHandler::OnSignalExchange;
  params.on_signal_message = PeerEventHandler::OnSignalMessage;
  params.on_signal_status = PeerEventHandler::OnSignalStatus;
  events->BindPeer(config_center_->CreateIdPeer(&params, dll_log_path_.c_str(), preferred_video_codec_));
  detached_presence_ = events;
  if (!events->bound_peer_ || MiniRtcInitRegistration(events->bound_peer_,
          [](const MiniRtcSessionSignal*, void*) { return -1; }) != 0) {
    CloseDetachedPresence();
    detached_presence_retry_ = now + kPresenceRefreshInterval;
    LOG_WARN("Could not start device presence queries in another Windows session");
    return;
  }
  detached_presence_retry_ = now + kSignalRetryInterval;
  LOG_INFO("Started controller presence queries in another Windows session");
}
#endif

void GuiRuntime::HandleConnectionStatusChange() {
  if (!IdConnectionsAllowed() || !HasRegistration()) return;
  MiniRtcPeerPtr* presence_peer = nullptr;
  const char* user = client_id_;
#ifdef _WIN32
  if (detached_presence_) {
    if (!detached_presence_->presence_connected_ || !DetachedHostFrontend()) return;
    presence_peer = detached_presence_->bound_peer_;
    user = detached_presence_->presence_id_.c_str();
  }
#endif
  if (!presence_peer && !signal_connected_) return;
  const auto now = std::chrono::steady_clock::now();
  if (now - last_presence_request_attempt_at_ < kPresenceRetryInterval) {
    return;
  }
  // Consume the flag before sending so a concurrent reconnect cannot lose its
  // refresh request. Keep it pending while disconnected or after a send error.
  const bool requested = need_to_send_recent_connections_.exchange(false);
  if (!requested && now < next_presence_refresh_at_) {
    return;
  }
  last_presence_request_attempt_at_ = now;
  const auto message =
      BuildDevicePresenceRequest(user, recent_connection_ids_, true, {},
                                 gallery_presence_ids_).dump();
  const int result = presence_peer
      ? MiniRtcSendSignalMessage(presence_peer, message.data(), message.size())
      : SendRegistrationMessage(message.data(), message.size());
  if (result == 0) {
    next_presence_refresh_at_ = now + kPresenceRefreshInterval;
  } else {
    need_to_send_recent_connections_ = true;
  }
}

void GuiRuntime::PollPendingIdJoins() {
  std::vector<std::shared_ptr<RemoteSession>> pending;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, props] : remote_sessions_) {
      if (props && props->polling_join_ && !props->closing_) pending.push_back(props);
    }
  }
  for (const auto& props : pending) PollIdJoin(props);
}

void GuiRuntime::PollIdJoin(const std::shared_ptr<RemoteSession>& props) {
  const auto phase = MiniRtcPollTrackedJoin(props->peer_, props->join_attempt_);
  switch (phase) {
    case MiniRtcJoinProgressWaitingForLogin:
    case MiniRtcJoinProgressSubmitted:
    case MiniRtcJoinProgressReceived:
      return;
    case MiniRtcJoinProgressLoginTimeout: props->join_error_ = "连接信令服务器超时，请检查网络后重试。"; break;
    case MiniRtcJoinProgressResponseTimeout: props->join_error_ = "等待连接应答超时，请重试。"; break;
    case MiniRtcJoinProgressReceivedTimeout: props->join_error_ = "对端已收到请求，但未能开始连接，请重试。"; break;
    case MiniRtcJoinProgressCertificateError: props->join_error_ = "服务器 TLS 证书校验失败"; break;
    case MiniRtcJoinProgressSignalInterrupted: props->join_error_ = "信令连接失败"; break;
    case MiniRtcJoinProgressSendFailed: props->join_error_ = "连接请求发送失败，请重试。"; break;
    case MiniRtcJoinProgressRemoteLeft: props->join_error_ = "设备离线"; break;
    case MiniRtcJoinProgressInvalidOffer:
    case MiniRtcJoinProgressUnknown: props->join_error_ = "对等连接失败"; break;
    case MiniRtcJoinProgressNegotiating:
      props->join_handed_off_ = true;
      break;
    case MiniRtcJoinProgressRejected:  // The structured rejection carries the cooldown and password prompt.
    case MiniRtcJoinProgressCancelled:
      break;
  }
  props->polling_join_ = false;
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - props->join_started_).count();
  LOG_INFO("ID join attempt={} result={} elapsed_ms={}", props->join_attempt_,
           static_cast<int>(phase), elapsed);
  if (props->join_error_) {
    CancelPendingConnection(props->remote_id_);
    CloseRemoteSession(props);
    ResetRemoteSessionResources(props);
    props->connection_auth_.Complete();
  }
}

void GuiRuntime::HandlePendingRejoins() {
  need_to_rejoin_ = false;
  std::vector<std::shared_ptr<RemoteSession>> pending;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, props] : remote_sessions_) {
      if (props && props->rejoin_ && !props->closing_)
        pending.push_back(props);
    }
  }
  for (const auto& props : pending) {
    // Password submission already entered the validating state. Let Join
    // report its result even when this device is absent from the presence
    // cache (for example, a newly added DeskHub device). A failed presence
    // probe has no auth callback and would leave the prompt validating forever.
    // A shared viewer still needs its stream window if Join replaces the peer.
    ConnectTo(props->remote_id_, props->remote_password_, props->remember_password_, true,
              {props->wall_managed_ && !props->stream_window_open_, props->view_only_.load(), false,
               props->recovery_from_, props->purpose_});
  }
}

void GuiRuntime::CancelPendingConnection(const std::string& remote_id) {
  pending_reconnects_.erase(remote_id);
  reconnect_errors_.erase(remote_id);
  if (auto props = FindRemoteSession(remote_id)) props->rejoin_ = false;
  std::lock_guard lock(pending_presence_probe_mutex_);
  if (pending_presence_remote_id_ != remote_id) return;
  pending_presence_probe_ = false;
  pending_presence_result_ready_ = false;
  pending_presence_online_ = false;
  pending_presence_remote_id_.clear();
  pending_presence_password_.clear();
  pending_presence_remember_password_ = false;
}

void GuiRuntime::HandlePendingPresenceProbe() {
  bool has_action = false;
  bool should_connect = false;
  bool remember_password = false;
  RemoteSession::StartMode mode;
  std::string remote_id;
  std::string password;

  {
    std::lock_guard<std::mutex> lock(pending_presence_probe_mutex_);
    if (!pending_presence_probe_ || (!pending_presence_result_ready_ && !DetachedHostFrontend())) {
      return;
    }

    has_action = true;
    // A detached frontend can still join with its own viewer peer.
    should_connect = !pending_presence_result_ready_ || pending_presence_online_;
    remote_id = pending_presence_remote_id_;
    password = pending_presence_password_;
    remember_password = pending_presence_remember_password_;
    mode = pending_presence_mode_;

    pending_presence_probe_ = false;
    pending_presence_result_ready_ = false;
    pending_presence_online_ = false;
    pending_presence_remote_id_.clear();
    pending_presence_password_.clear();
    pending_presence_remember_password_ = false;
  }

  if (!has_action) {
    return;
  }

  if (should_connect) {
    ConnectTo(remote_id, password.c_str(), remember_password, true, mode);
    return;
  }

  offline_warning_text_ =
      localization::device_offline[localization_language_index_];
  show_offline_warning_window_ = true;
}

void GuiRuntime::HandlePresenceProbeTimeout() {
  const auto now = std::chrono::steady_clock::now();

  bool presence_probe_timed_out = false;
  std::string presence_remote_id;
  {
    std::lock_guard<std::mutex> lock(pending_presence_probe_mutex_);
    if (pending_presence_probe_ && !pending_presence_result_ready_ &&
        now - pending_presence_probe_started_at_ >= kPresenceProbeTimeout) {
      presence_probe_timed_out = true;
      presence_remote_id = pending_presence_remote_id_;
      pending_presence_probe_ = false;
      pending_presence_result_ready_ = false;
      pending_presence_online_ = false;
      pending_presence_remote_id_.clear();
      pending_presence_password_.clear();
      pending_presence_remember_password_ = false;
    }
  }

  if (presence_probe_timed_out) {
    offline_warning_text_ =
        localization::device_offline[localization_language_index_];
    show_offline_warning_window_ = true;
    LOG_WARN("Presence probe timed out");
  }
}

void GuiRuntime::HandleServerControllerDisconnected(
    const std::string& remote_id, const char* reason) {
  if (auto events = ControllerEvents(remote_id)) {
    events->ClipboardText().Forget(remote_id);
    transfers_.Cancel(events.get(), remote_id);
  }
  {
    std::lock_guard lock(display_resolution_commands_mutex_);
    initial_display_resolutions_.erase(remote_id);
  }

  bool has_connected_controller = false;
  std::string remaining_controller_id;
  {
    std::unique_lock lock(connection_status_mutex_);
    connection_status_.erase(remote_id);
    if (file_controllers_.erase(remote_id)) {
      controller_connection_epochs_.erase(remote_id);
      controller_hosts_.erase(remote_id);
      controller_history_.erase(remote_id);
      incoming_controllers_changed_ = true;
      return;
    }
    controller_connection_epochs_.erase(remote_id);
    controller_displays_.erase(remote_id);
    cursor_image_controllers_.erase(remote_id);
    incoming_controllers_changed_ = true;
    preview_subscriptions_.Remove(remote_id);
    if (pending_disconnect_lock_ && pending_disconnect_lock_->id == remote_id)
      pending_disconnect_lock_.reset();
    bool lock_on_disconnect = config_center_->IsLockOnDisconnect() && !UsesHostMirror(remote_id);
#ifdef _WIN32
    if (unattended_host_ && id_router_.HasGuiSessions()) lock_on_disconnect = false;
#endif
    const bool displays_off = (lock_on_disconnect || disconnect_lock_.DisplaySleepPending()) &&
        disconnect_lock_.IsOnlyController(remote_id) && PrivacyDisplaysOff();
#ifdef _WIN32
    // Acquire before Disconnected() can release the virtual output. A manual
    // lock may already have acquired the hold before requesting the lock.
    if (displays_off && !privacy_restore_hold_)
      privacy_restore_hold_ = HoldWindowsPrivacyDisplayRestore();
#endif
    disconnect_lock_.Disconnected(remote_id, lock_on_disconnect, displays_off);
    devices_.OnControllerConnectionsChanged(remote_id);
    remote_input_.Disconnect(remote_id);
    controller_hosts_.erase(remote_id);
    controller_history_.erase(remote_id);
    codec_status_controllers_.erase(remote_id);
    privacy_sessions_.Disconnected(remote_id);
    for (const auto& [id, status] : connection_status_) {
      if (status != MiniRtcConnectionConnected || file_controllers_.contains(id)) continue;
      has_connected_controller = true;
      if (remaining_controller_id.empty()) {
        remaining_controller_id = id;
      }
    }
#if _WIN32
    windows_rdp_handoff_connected_->store(has_connected_controller,
                                          std::memory_order_relaxed);
#endif
    if (!has_connected_controller) {
      ++display_resolution_epoch_;
      // Serialize recovery with privacy admission on a concurrent reconnect.
      privacy_.Disconnected();
      if (managed_host_frontend_) privacy_.CaptureChanged(false);
    }
  }
  clipboard_.ForgetWeb(remote_id);
  ReleaseIncomingMicrophone(remote_id);
  if (has_connected_controller) {
    remote_client_id_ = remaining_controller_id;
    return;
  }

  LOG_INFO("Last remote controller disconnected; recovering privacy, reason={}",
           reason ? reason : "unknown");
  is_server_mode_ = false;
  // Direct sends hold a callback lease. SessionManager::Dispose drains it
  // off the UI thread before destroying the peer.
  if (remote_id.starts_with("lan/"))
    devices_.StopIdleSpeakerCapturer();
  else
    devices_.StopSpeakerCapturer();
  start_mouse_controller_ = false;
  remote_client_id_.clear();
  audio_capture_ = false;
}

void GuiRuntime::SendDisconnectLockResult(const std::string& id, uint32_t request, bool accepted) {
  RemoteAction reply{};
  reply.type = ControlType::disconnect_lock_result;
  reply.lock_request_id = request;
  reply.lock_accepted = accepted;
  const auto message = reply.to_json();
  SendControllerData(id, message.data(), message.size(), control_data_label_.c_str());
}

void GuiRuntime::QueueDisconnectLock(const std::string& id, PeerEventHandler* source, uint32_t request) {
  if (ControllerEvents(id).get() != source || !IsAuthorizedController(id)) return;
#if defined(__linux__) && !defined(__OHOS__)
  if (greeter_ && (!x11_host_ || !x11_host_->LockPolicy())) {
    SendDisconnectLockResult(id, request, false);
    return;
  }
#endif
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  {
    std::unique_lock lock(connection_status_mutex_);
    const auto epoch = controller_connection_epochs_.find(id);
    if (epoch != controller_connection_epochs_.end() && disconnect_lock_.IsOnlyController(id) &&
        !config_center_->IsLockOnDisconnect() && !pending_disconnect_lock_) {
      pending_disconnect_lock_ = {id, request, epoch->second,
          std::chrono::steady_clock::now() + std::chrono::seconds(3)};
      return;
    }
  }
#endif
  SendDisconnectLockResult(id, request, false);
}

bool GuiRuntime::PrivacyDisplaysOff() const {
#ifdef _WIN32
  // Automatic matching shares the output guard, but must not schedule a
  // privacy restore hold or a display sleep on an ordinary disconnect.
  if (virtual_follow_.phase != VirtualFollow::Phase::inactive &&
      !WindowsPrivacyUsesVirtualFollow()) return false;
  // The GUI owns the privacy guard even when the persistent host owns the connection.
  if (unattended_host_)
    return local_gui_ready_ && GetWindowsPrivacyOutputState() == PrivacyOutputState::isolated;
  // Isolation can precede the first confirmed frame on a sleeping console.
  return privacy_.Snapshot().physical_displays_off ||
         (privacy_.PreparingDisplayOff() &&
          GetWindowsPrivacyOutputState() == PrivacyOutputState::isolated);
#else
  return false;
#endif
}

void GuiRuntime::HandleScreenLock() {
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  std::optional<PendingDisconnectLock> request;
  std::pair<bool, bool> policy;
  {
    std::unique_lock lock(connection_status_mutex_);
    request = std::exchange(pending_disconnect_lock_, std::nullopt);
    policy = {config_center_->IsLockOnDisconnect(), HasOtherLockControllers()};
  }
#if defined(__linux__) && !defined(__OHOS__)
  if (x11_desktop_) x11_desktop_->PublishLockPolicy({policy.first, policy.second});
#endif
  if (request && IsAuthorizedController(request->id)) {
    // The session bus query can block. Recheck the connection and deadline under the mutex afterwards.
    const bool already_locked = std::chrono::steady_clock::now() < request->deadline &&
                                QueryScreenLock() == ScreenLockState::locked;
    std::unique_lock lock(connection_status_mutex_);
    const auto epoch = controller_connection_epochs_.find(request->id);
    if (epoch != controller_connection_epochs_.end() && epoch->second == request->epoch) {
      // LockWorkStation can trigger privacy recovery before the peer disconnects.
      const bool displays_off = PrivacyDisplaysOff();
      bool accepted = !stopping_ && !config_center_->IsLockOnDisconnect() &&
          disconnect_lock_.IsOnlyController(request->id) && !HasOtherLockControllers() &&
          std::chrono::steady_clock::now() < request->deadline;
      if (accepted) {
#ifdef _WIN32
        if (displays_off && !privacy_restore_hold_)
          privacy_restore_hold_ = HoldWindowsPrivacyDisplayRestore();
#endif
        accepted = already_locked || LockScreen();
      }
      if (accepted && displays_off) disconnect_lock_.ScheduleDisplaySleep();
      lock.unlock();
      SendDisconnectLockResult(request->id, request->request, accepted);
    }
  }
  if (advertised_disconnect_policy_ != policy) {
    advertised_disconnect_policy_ = policy;
    RefreshHostCapabilities();
  }
#endif
  // Recheck admission after querying Windows so that a new connection
  // cancels both the pending lock and any delayed display sleep.
  std::unique_lock lock(connection_status_mutex_);
#ifdef _WIN32
  if (stopping_ || HasOtherLockControllers()) disconnect_lock_.CancelDisplaySleep();
  if (disconnect_lock_.ShouldCheckDisplaySleep()) {
    lock.unlock();
    const bool locked = IsCurrentProcessSession(WTSGetActiveConsoleSessionId()) &&
                        QueryScreenLock() == ScreenLockState::locked;
    const bool restored = GetWindowsPrivacyOutputState() == PrivacyOutputState::inactive;
    lock.lock();
    LASTINPUTINFO input{sizeof(input)};
    if (stopping_ || HasOtherLockControllers() || !GetLastInputInfo(&input)) {
      disconnect_lock_.CancelDisplaySleep();
    } else if (disconnect_lock_.HoldingDisplayIsolation()) {
      if (!disconnect_lock_.CanKeepDisplayIsolation(locked, input.dwTime) ||
          !RenewWindowsPrivacyDisplayRestoreHold())
        disconnect_lock_.CancelDisplaySleep();
    } else if (disconnect_lock_.TakeDisplaySleep(locked, privacy_restore_hold_ || restored,
                                                 input.dwTime)) {
      if (CanRequestDisplaySleep()) {
        // Creating a window and processing WM_SYSCOMMAND can dispatch UI messages.
        auto hold = std::move(privacy_restore_hold_);
        lock.unlock();
        RequestDisplaySleep(std::move(hold));
        return;
      }
      if (privacy_restore_hold_ && RenewWindowsPrivacyDisplayRestoreHold()) {
        disconnect_lock_.HoldDisplayIsolation(input.dwTime);
        LOG_INFO("Keeping physical displays isolated after lock without a monitor power command");
      } else {
        LOG_WARN("Cannot keep physical displays isolated after lock");
      }
    }
  }
#endif
  const auto automatic = disconnect_lock_.TakeRequest(
      config_center_->IsLockOnDisconnect() && !HasOtherLockControllers());
#ifdef _WIN32
  if (automatic != DisconnectLockPolicy::Request::lock_and_sleep_displays &&
      !disconnect_lock_.DisplaySleepPending())
    privacy_restore_hold_.reset();
#endif
  if (automatic == DisconnectLockPolicy::Request::none) return;
  // Restore while the interactive desktop is still available. This forced
  // path does not reacquire connection_status_mutex_.
  RestoreHostDisplayResolutions(true);
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  if (LockScreen() || (automatic == DisconnectLockPolicy::Request::lock_and_sleep_displays &&
                       QueryScreenLock() == ScreenLockState::locked)) {
    LOG_INFO("Requested screen lock after last controller disconnected");
    if (automatic == DisconnectLockPolicy::Request::lock_and_sleep_displays)
      disconnect_lock_.ScheduleDisplaySleep();
  }
#endif
}

int GuiRuntime::RequestSingleDevicePresence(const std::string& remote_id,
                                            const char* password,
                                            bool remember_password, RemoteSession::StartMode mode) {
  if (!IdConnectionsAllowed() || !signal_connected_ || !HasRegistration()) {
    return -1;
  }

  {
    std::lock_guard<std::mutex> lock(pending_presence_probe_mutex_);
    pending_presence_probe_ = true;
    pending_presence_result_ready_ = false;
    pending_presence_online_ = false;
    pending_presence_probe_started_at_ = std::chrono::steady_clock::now();
    pending_presence_remote_id_ = remote_id;
    pending_presence_password_ = password ? password : "";
    pending_presence_remember_password_ = remember_password;
    pending_presence_mode_ = mode;
  }

  const auto s = BuildDevicePresenceRequest(
                     client_id_, recent_connection_ids_, false, remote_id,
                     gallery_presence_ids_)
                     .dump();

  int ret = SendRegistrationMessage(s.data(), s.size());
  if (ret != 0) {
    std::lock_guard<std::mutex> lock(pending_presence_probe_mutex_);
    pending_presence_probe_ = false;
    pending_presence_result_ready_ = false;
    pending_presence_online_ = false;
    pending_presence_remote_id_.clear();
    pending_presence_password_.clear();
    pending_presence_remember_password_ = false;
  }

  return ret;
}

bool GuiRuntime::CanRegisterDevice() {
  if (server_switching_ || settings_.HasPendingPasswordChange() ||
      !IdConnectionsAllowed() || signal_connected_ || !HasRegistration() ||
      !config_center_->IsSelfHosted()) return false;
  {
    std::lock_guard lock(password_change_mutex_);
    if (password_change_pending_ || credential_recovery_in_progress_) return false;
  }
#ifdef _WIN32
  if (managed_host_frontend_)
    return local_host_status_.values.value("identity_rejected", false);
#endif
  return peer_events_ && peer_events_->Login().IdentityRejected();
}

void GuiRuntime::TickSignalReconnect() {
  if (network_time_ != NetworkTimeStatus::System || config_center_->IsRoughtimeEnabled())
    UpdateNetworkTime();
  const auto status = signal_status_.load();
  // MiniRTC owns transport backoff (including server retry_after and TLS
  // failures). A stalled setup or login can remain offline with no retry queued.
  if (managed_host_frontend_ || !HasRegistration() || !IdConnectionsAllowed() ||
      status == MiniRtcSignalConnected || status == MiniRtcSignalReconnecting ||
      status == MiniRtcSignalServerRestarting ||
      status == MiniRtcSignalTlsCertError || peer_events_->Login().IdentityRejected()) {
    signal_retry_at_ = {};
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (signal_retry_at_ == std::chrono::steady_clock::time_point{}) {
    signal_retry_at_ = now + kSignalRetryInterval;
  } else if (now >= signal_retry_at_) {
    LOG_INFO("Signaling still offline after two minutes; retrying connection");
    ForceSignalReconnect();
  }
}

int GuiRuntime::ForceSignalReconnect(bool register_device) {
  if (server_switching_ || !IdConnectionsAllowed()) return -1;
  if (!HasRegistration()) {
    LOG_WARN("Signal reconnect requested with no connection peer");
    return -1;
  }
  if (register_device && (!CanRegisterDevice() || HasActiveSession())) return -1;
#ifdef _WIN32
  if (managed_host_frontend_) {
    if (local_reconnect_deadline_) return 0;
    nlohmann::json message{{"op", "reconnect"}, {"request", ++local_reconnect_request_}};
    if (register_device) {
      message["op"] = "register_device";
      message["device"] = std::string(client_id_);
      message["server"] = config_center_->GetSignalServerHost();
      message["port"] = config_center_->GetSignalServerPort();
    }
    if (!SendLocalHostCommand(std::move(message))) {
      if (register_device || !local_host_) return -1;
      // The service can have stopped since GUI startup. Keep one ordinary
      // retry for the next authenticated pipe and keep SCM calls off the UI.
      local_reconnect_on_attach_ = true;
      local_host_->Reconnect();
      session_cleanup_queue_.PostTask([] { StartCrossDeskService(); });
    }
    local_reconnect_deadline_ = GetTickCount64() + 10000;
    return 0;
  }
#endif
  if (register_device && !peer_events_->Login().RequestRegistration()) return -1;
  signal_retry_at_ = {};
#ifdef _WIN32
  const auto registration = registration_.load();
  const int result = registration ? registration->Reconnect() : PeerReconnectSignal(peer_);
#else
  const int result = PeerReconnectSignal(peer_);
#endif
  if (register_device && result != 0) peer_events_->Login().CancelRegistration();
  return result;
}

void GuiRuntime::CloseRemoteSession(std::shared_ptr<RemoteSession> props) {
  if (!props) return;
  if (microphone_target_ == props) StopMicrophone();
  if (props->peer_events_ && props->connection_established_)
    transfers_.Cancel(props->peer_events_.get(), props->remote_id_);
  if (props->lan_session_ && !props->lan_session_->closing) {
    if (lan_) lan_->Close(props->lan_session_);
    return;
  }
  if (props->closing_.exchange(true)) return;
  if (props->join_attempt_) {
    MiniRtcCancelTrackedJoin(props->peer_, props->join_attempt_);
    props->polling_join_ = false;
  }
  MuteRemoteAudio(props);
  if (props->peer_events_) {
    props->peer_events_->StopAccepting();
    transfers_.Cancel(props->peer_events_.get());
  }
  transfers_.ArchiveSession(props);
  props->connection_established_ = false;
  props->streaming_ = false;
  props->connection_status_.store(MiniRtcConnectionClosed);
  std::shared_ptr<std::vector<unsigned char>> frame_snapshot;
  int video_width = 0;
  int video_height = 0;
  const bool save_preview = config_center_->IsSaveRemotePreviews();
  if (save_preview) {
    std::lock_guard<std::mutex> lock(props->video_frame_mutex_);
    frame_snapshot = props->front_frame_;
    video_width = props->video_width_;
    video_height = props->video_height_;
    if ((!frame_snapshot || frame_snapshot->empty()) &&
        props->thumbnail_frame_ && !props->thumbnail_frame_->empty()) {
      frame_snapshot = props->thumbnail_frame_;
      video_width = props->thumbnail_width_;
      video_height = props->thumbnail_height_;
    }
  }
  auto native_renderer = props->GetVideoRenderer();
  if (save_preview && (!frame_snapshot || frame_snapshot->empty()) &&
      native_renderer) {
    auto native_snapshot = std::make_shared<std::vector<unsigned char>>();
    if (native_renderer->CopyLatestNv12(props->remote_id_,
                                        native_snapshot.get(), &video_width,
                                        &video_height)) {
      frame_snapshot = std::move(native_snapshot);
    }
  }

  if (native_renderer) {
    native_renderer->DiscardStream(props->remote_id_);
    NotifyVideoFrameReady(*props);
  }

  MiniRtcPeerPtr* peer = nullptr;
  {
    // Audio/clipboard senders hold a shared map lock while using this pointer.
    std::unique_lock lock(remote_sessions_mutex_);
    peer = std::exchange(props->peer_, nullptr);
  }
  HostPlatform platform;
  {
    std::lock_guard lock(props->remote_version_mutex_);
    platform = props->recent_platform_;
  }
  const auto queued_at = std::chrono::steady_clock::now();
  const auto peer_closed = peer && !props->lan_session_
      ? QueueIdPeerClose(peer, props->peer_events_, props->remote_id_)
      : std::shared_future<void>{};
  session_cleanup_tasks_[props->remote_id_] = session_cleanup_queue_.PostTask(
      [props, peer_closed, frame_snapshot, video_width, video_height, platform,
       thumbnail = props->history_store_, queued_at,
       warned = props->password_save_warning_shown_, &warning = password_save_warning_]() mutable {
        if (peer_closed.valid()) peer_closed.get();
        else if (props->peer_events_) props->peer_events_->Deactivate();
        if (thumbnail && props->was_connected_) {
          const char* nv12 = frame_snapshot && !frame_snapshot->empty()
              ? reinterpret_cast<const char*>(frame_snapshot->data()) : nullptr;
          const auto direct = props->lan_session_;
          const Thumbnail::LanTarget target =
              direct ? Thumbnail::LanTarget{direct->target.address,
                                            direct->target.port,
                                            direct->channel->peer_fingerprint}
                     : Thumbnail::LanTarget{};
          const auto& record_id = props->DeviceRecordId();
          bool password_failed = false;
          if (thumbnail->SaveToThumbnail(
                  nv12, video_width, video_height, record_id,
                  props->remote_host_name_,
                  props->remember_password_ ? props->remote_password_ : "",
                  platform, direct ? &target : nullptr, props->history_generation_,
                  props->history_password_revision_, props->used_temporary_password_,
                  &password_failed) != 0) {
            LOG_ERROR("Failed to save recent connection");
          }
          if (password_failed && !warned) warning = true;
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - queued_at).count();
        LOG_INFO("Session cleanup completed in {} ms", elapsed);
      });
}

void GuiRuntime::CloseServerController(const std::string& remote_id) {
  if (auto events = ControllerEvents(remote_id)) transfers_.Cancel(events.get(), remote_id);
  if (remote_id.rfind("lan/", 0) == 0) {
    std::shared_ptr<lan::Session> session;
    {
      std::shared_lock lock(remote_sessions_mutex_);
      if (auto it = lan_controllers_.find(remote_id);
          it != lan_controllers_.end())
        session = it->second.session;
    }
    if (session && lan_) lan_->Close(session);
    return;
  }
#if defined(__linux__) && !defined(__OHOS__)
  if (x11_desktop_) return x11_desktop_->Disconnect(remote_id);
#endif
  if (!HasRegistration() || remote_id.empty() || controller_cleanup_tasks_.count(remote_id))
    return;
  auto events = ControllerEvents(remote_id);
  if (!events) return;
  controller_cleanup_tasks_[remote_id] = session_cleanup_queue_.PostTask(
      [peer = events->BoundPeer(peer_), events, transmission_id = std::string(client_id_), remote_id] {
        auto callback = events->EnterCallback();
        if (!callback) return;
        if (PeerDisconnectPeerConnection(peer, transmission_id.c_str(),
                                     remote_id.c_str()) != 0) {
          LOG_WARN("Could not queue controller disconnect notification");
        }
      });
}

void GuiRuntime::CloseConnectionPeer() {
#ifdef _WIN32
  CloseDetachedPresence();
#endif
  signal_retry_at_ = {};
  if (!HasRegistration()) {
    announcements_.Reset();
    return;
  }
  {
    std::lock_guard lock(controller_trust_mutex_);
    std::erase_if(controller_trust_, [this](const auto& item) {
      return item.second.events == peer_events_.get();
    });
  }
  ++registration_generation_;
  peer_events_->StopAccepting();
#ifdef _WIN32
  if (unattended_host_ || managed_host_frontend_) {
    if (unattended_host_) {
      id_router_.DetachGui(true);
      peer_events_->Deactivate();
    }
    else {
      std::lock_guard lock(endpoint_mutex_);
      if (endpoint_attachment_ && local_host_)
        local_host_->Send({{"op","rtc_reset"},{"attachment",endpoint_attachment_}}, endpoint_pipe_generation_);
    }
    ResetEndpointRoutes();
    if (unattended_host_) ResetEndpointPeers();
  }
#endif
  transfers_.Cancel(peer_events_.get());
  announcements_.Reset();
  std::vector<std::string> controllers;
  {
    std::shared_lock lock(connection_status_mutex_);
    for (const auto& [id, status] : connection_status_)
      if (id.rfind("lan/", 0) != 0) controllers.push_back(id);
  }
  for (const auto& id : controllers)
    HandleServerControllerDisconnected(id, "peer_closed");
#ifdef _WIN32
  {
    std::lock_guard lock(local_host_state_mutex_);
    mirrored_controllers_.clear();
    detached_mirror_history_.clear();
    local_controller_info_.clear();
    local_host_status_.controllers_dirty = true;
  }
#endif
  signal_connected_ = false;
  device_presence_cache_.SetSignalConnected(false);
  signal_status_ = MiniRtcSignalClosed;
  MiniRtcPeerPtr* peer;
  {
    std::unique_lock lock(remote_sessions_mutex_);
    peer = std::exchange(peer_, nullptr);
  }
  // The same serial queue also owns outstanding controller disconnects, so
  // these finish before the shared peer is destroyed.
#ifdef _WIN32
  if (auto registration = registration_.exchange(nullptr)) {
    connection_peer_cleanup_ = QueueIdClose([registration, id = std::string(client_id_)] {
      registration->Close(id);
    }, client_id_);
    return;
  }
#endif
  connection_peer_cleanup_ = QueueIdPeerClose(peer, peer_events_, client_id_);
}

void GuiRuntime::CloseAllRemoteSessions() {
  CloseConnectionPeer();
  is_client_mode_ = false;
  pending_reconnects_.clear();
  reconnect_errors_.clear();
  std::vector<std::shared_ptr<RemoteSession>> sessions;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [id, props] : remote_sessions_) sessions.push_back(props);
  }
  for (const auto& props : sessions) CloseRemoteSession(props);
  {
    std::unique_lock lock(remote_sessions_mutex_);
    remote_sessions_.clear();
  }
}

void GuiRuntime::HandleSessionCleanup() {
  transfers_.Poll();
  PollIdPeerCloses();
  auto completed = [](auto& task) {
    if (!task.valid() || task.wait_for(std::chrono::seconds(0)) !=
                             std::future_status::ready) return false;
    try {
      task.get();
    } catch (const std::exception& error) {
      LOG_ERROR("Connection cleanup failed: {}", error.what());
    }
    task = {};
    return true;
  };
  completed(connection_peer_cleanup_);
  for (auto it = controller_cleanup_tasks_.begin();
       it != controller_cleanup_tasks_.end();) {
    if (completed(it->second)) it = controller_cleanup_tasks_.erase(it);
    else ++it;
  }
  for (auto it = session_cleanup_tasks_.begin(); it != session_cleanup_tasks_.end();) {
    if (it->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
      ++it;
      continue;
    }
    try {
      it->second.get();
    } catch (const std::exception& error) {
      LOG_ERROR("Session cleanup failed: {}", error.what());
      if (const auto pending = pending_reconnects_.find(it->first); pending != pending_reconnects_.end())
        reconnect_errors_[it->first] = {"上一次连接清理失败，请稍后重试。", pending->second.mode};
    }
    it = session_cleanup_tasks_.erase(it);
    reload_recent_connections_ = true;
    recent_connection_image_save_time_ = 0;
  }
  std::vector<std::pair<std::string, PendingReconnect>> reconnects;
  const auto now = std::chrono::steady_clock::now();
  for (auto it = pending_reconnects_.begin(); it != pending_reconnects_.end();) {
    const auto& id = it->first;
    const auto* close = FindIdPeerClose(id);
    if (close && !close->completion.valid())
      reconnect_errors_[id] = {"上一次连接清理失败，请稍后重试。", it->second.mode};
    if (!reconnect_errors_.count(id)) {
      if (now >= it->second.deadline)
        reconnect_errors_[id] = {"上一次连接仍在清理，请稍后重试。", it->second.mode};
      else if (close || session_cleanup_tasks_.count(id)) {
        ++it;
        continue;
      } else {
        reconnects.emplace_back(id, std::move(it->second));
      }
    }
    it = pending_reconnects_.erase(it);
  }
  for (const auto& [id, request] : reconnects) {
    const auto origin = request.mode.recovery_from;
    const int result = ConnectTo(id, request.password.c_str(), request.remember_password,
                                 origin != 0, request.mode);
    if (origin && result != 0)
      reconnect_errors_[id] = {"对等连接失败", request.mode};
  }
}

void GuiRuntime::WaitForSessionCleanup() {
  pending_reconnects_.clear();
  reconnect_errors_.clear();
  auto drain = [](auto& task) {
    if (!task.valid()) return;
    try {
      task.get();
    } catch (const std::exception& error) {
      LOG_ERROR("Connection cleanup failed: {}", error.what());
    }
  };
  drain(connection_peer_cleanup_);
  connection_peer_cleanup_ = {};
  for (auto& close : id_peer_closes_)
    if (close.completion.valid()) close.completion.wait();
  PollIdPeerCloses();
  for (auto& [id, task] : controller_cleanup_tasks_) drain(task);
  controller_cleanup_tasks_.clear();
  for (auto& [id, task] : session_cleanup_tasks_) {
    try {
      task.get();
    } catch (const std::exception& error) {
      LOG_ERROR("Session cleanup failed");
      LOG_DEBUG("Session cleanup failed for [{}]: {}", id, error.what());
    }
  }
  session_cleanup_tasks_.clear();
}

void GuiRuntime::ResetRemoteSessionResources(
    std::shared_ptr<RemoteSession> props) {
  props->net_traffic_stats_.Reset();
  props->received_video_stats_.Reset();
  {
    std::lock_guard lock(props->gallery_frame_mutex_);
    props->gallery_video_latency_->Reset();
    props->gallery_frame_timing_ = {};
  }
  {
    std::lock_guard<std::mutex> lock(props->video_frame_mutex_);
    LogVideoFrameDiagnostics(props->remote_id_, props->video_latency_->Reset());
    props->ResetVideoFramesLocked();
    props->stream_cleanup_pending_ = false;
  }
  {
    std::lock_guard<std::mutex> lock(props->remote_cursor_state_mutex_);
    props->remote_cursor_state_ = {};
    props->cursor_images_.Clear();
    props->remote_cursor_state_received_ = false;
    props->cursor_presentation_ = {};
  }
}

std::shared_ptr<GuiRuntime::RemoteSession> GuiRuntime::FindRemoteSession(
    const std::string& remote_id) {
  if (remote_id.empty()) {
    return nullptr;
  }

  std::shared_lock lock(remote_sessions_mutex_);
  auto it = remote_sessions_.find(remote_id);
  if (it == remote_sessions_.end()) {
    if (remote_id.rfind("lan-", 0) == 0)
      for (const auto& [_, props] : remote_sessions_)
        if (!props->closing_ && props->lan_record_id_ == remote_id)
          return props;
    return nullptr;
  }
  return it->second;
}

int GuiRuntime::ConnectTo(const std::string& remote_id, const char* password,
                          bool remember_password, bool bypass_presence_check,
                          RemoteSession::StartMode mode) {
  const bool background = mode.background;
  const bool interactive = !background && !mode.recovery_from;
  if (!IdConnectionsAllowed()) return -1;
  const auto stale = FindRemoteSession(remote_id);
  if (background && stale && stale->recovery_from_) return -1;
  if (mode.recovery_from && (!stale || stale->recovery_from_ != mode.recovery_from ||
      exit_ || server_switching_ || !stale->stream_window_open_ || stale->wall_managed_ ||
      stale->remote_close_pending_ || stale->remote_trust_rejected_)) return -1;
  if (background) {
    // A wall request can create the shared peer while a foreground request
    // is still checking presence. Honor its input mode from the first packet.
    std::lock_guard lock(pending_presence_probe_mutex_);
    mode.view_only = mode.view_only || (stale && stale->view_only_) ||
        (pending_presence_probe_ && pending_presence_remote_id_ == remote_id && pending_presence_mode_.view_only);
  }
  if (stale) {
    const auto auth = stale->connection_auth_.Get();
    // Reopening a rejected Join should show the prompt even if a saved
    // password exists. An explicit edit after the attempt is a new credential.
    const bool reopen_prompt = mode.load_saved_password && stale->peer_ &&
        !stale->closing_ && stale->join_attempt_ && auth.password_required &&
        stale->history_password_revision_ == thumbnail_->PasswordRevision(remote_id);
    if (auth.retry_after > 0 || reopen_prompt) {
      if (interactive) {
        if (!stale->FilesOnly()) stale->stream_window_open_ = true;
        connection_dialog_target_ = remote_id;
        show_connection_status_window_ = true;
      }
      stale->rejoin_ = false;
      return 0;
    }
  }
  // A failed peer teardown is retained even after its session cleanup future is consumed.
  auto* close = FindIdPeerClose(remote_id);
  if (!pending_reconnects_.count(remote_id)) {
    reconnect_errors_.erase(remote_id);
    if (close && !close->completion.valid())
      close->completion = session_cleanup_queue_.PostTask(close->destroy).share();
  }
  if (close || session_cleanup_tasks_.count(remote_id) || pending_reconnects_.count(remote_id)) {
    pending_reconnects_.try_emplace(remote_id, PendingReconnect{
        password ? password : "", remember_password, mode});
    if (interactive) {
      auto& queued = pending_reconnects_.at(remote_id);
      queued.mode.background = false;
      if (!queued.mode.recovery_from) queued.mode.purpose = mode.purpose;
      queued.mode.view_only = queued.mode.recovery_from
          ? queued.mode.view_only || mode.view_only : mode.view_only;
      connection_dialog_target_ = remote_id;
      show_connection_status_window_ = true;
    }
    LOG_INFO("Reconnect queued until previous peer is destroyed");
    return 0;
  }
  // A DeskHub request may bypass presence checks while a server switch is
  // draining the old peer. Its connection template still points at that server.
  if (!HasRegistration()) return -1;
  LOG_INFO("Connecting to remote device");
  LOG_DEBUG("Connect to [{}]", remote_id);
  if (interactive) connection_dialog_target_ = remote_id;

  bool exists = stale != nullptr;
  if (stale) {
    // A failed CreatePeer or a completed close can leave a session record
    // without a reusable peer. Recreate it instead of leaving the UI in
    // Connecting forever while JoinConnection has nothing to call.
    if (stale->peer_ == nullptr) {
      std::unique_lock lock(remote_sessions_mutex_);
      auto it = remote_sessions_.find(remote_id);
      if (it != remote_sessions_.end() && it->second == stale) {
        remote_sessions_.erase(it);
        exists = false;
        LOG_INFO("Recreating stale remote session before connect");
      }
    }
    if (exists && !stale->closing_.load() &&
        !stale->connection_established_) {
      const auto status = stale->connection_status_.load();
      const bool rejected = stale->join_attempt_ &&
          MiniRtcPollTrackedJoin(stale->peer_, stale->join_attempt_) == MiniRtcJoinProgressRejected;
      if (rejected || status == MiniRtcConnectionDisconnected ||
          status == MiniRtcConnectionProxyRelayUnavailable ||
          status == MiniRtcConnectionFailed ||
          status == MiniRtcConnectionClosed) {
        pending_reconnects_[remote_id] = {password ? password : "", remember_password, mode};
        CloseRemoteSession(stale);
        LOG_INFO("Reconnecting after terminal peer status {}",
                 static_cast<int>(status));
        return 0;
      }
    }
  }

  // Resolve autofill only after the previous peer and its history writes
  // have drained. An empty result must never inherit the previous password.
  std::string saved_password;
  if (mode.load_saved_password && (!exists || !stale->join_attempt_)) {
    saved_password = thumbnail_->LoadConnectionPassword(
        remote_id, background ? Thumbnail::ConnectionOrigin::Background
                              : Thumbnail::ConnectionOrigin::Foreground);
    if (mode.recovery_from && !TemporaryPassword::Normalize(saved_password).empty())
      saved_password.clear();
    password = saved_password.c_str();
    remember_password = !saved_password.empty();
    mode.load_saved_password = remember_password;
  }
  // Wall requests, including deferred reconnects, must not replace the single
  // interactive presence probe. Join reports availability for each session.
  if (!exists && !background && !bypass_presence_check && !DetachedHostFrontend() &&
      (!password || !*password) &&
      !device_presence_cache_.IsOnline(remote_id)) {
    int ret = RequestSingleDevicePresence(remote_id, password,
                                          remember_password, mode);
    if (ret != 0 && DetachedHostFrontend()) {
      return ConnectTo(remote_id, password, remember_password, true, mode);
    }
    if (ret != 0) {
      offline_warning_text_ =
          localization::device_offline[localization_language_index_];
      show_offline_warning_window_ = true;
      LOG_WARN("Presence probe failed, ret={}", ret);
    } else {
      LOG_INFO("Presence probe requested before connect");
    }
    return -1;
  }

  if (!exists) {
    MiniRtcPeerPtr* peer_to_init = nullptr;
    std::string local_id;

    {
      std::unique_lock unique_lock(remote_sessions_mutex_);
      if (remote_sessions_.find(remote_id) == remote_sessions_.end()) {
        remote_sessions_[remote_id] = std::make_shared<RemoteSession>(mode);
        auto props = remote_sessions_[remote_id];
        props->history_store_ = thumbnail_;
        props->history_generation_ = thumbnail_->RecordGeneration(remote_id);
        props->history_password_revision_ = thumbnail_->PasswordRevision(remote_id);
        props->local_id_ = "C-" + std::string(client_id_);
        props->remote_id_ = remote_id;
        InitializeViewerPreferences(*props, nlohmann::json::array({"signal",
            config_center_->GetSignalServerHost(), config_center_->GetSignalServerPort(),
            remote_id}).dump());
        if (mode.recovery_from) {
          props->control_mouse_ = !mode.view_only && stale->control_mouse_;
          props->enable_mouse_control_ = props->control_mouse_;
          props->clipboard_sync_enabled_ = stale->clipboard_sync_enabled_.load();
          props->net_traffic_stats_button_pressed_ = stale->net_traffic_stats_button_pressed_;
        }
        memcpy(&props->params_, &params_, sizeof(MiniRtcParams));
        props->params_.user_id = props->local_id_.c_str();
        props->params_.on_renegotiation = nullptr;
        if (mode.FilesOnly()) {
          props->params_.enable_renegotiation = false;
          props->params_.on_receive_video_frame = nullptr;
          props->params_.on_receive_audio_buffer = nullptr;
          props->params_.hardware_acceleration = false;
        } else {
          props->params_.on_receive_video_frame = PeerEventHandler::OnReceiveVideoBuffer;
        }
        props->peer_events_ = std::make_shared<PeerEventHandler>(*this);
        props->peer_events_->BindIdViewer(remote_id);
        props->params_.user_data = props->peer_events_.get();
        props->peer_ = config_center_->CreateIdPeer(&props->params_, dll_log_path_.c_str(), preferred_video_codec_);

        props->connection_status_.store(MiniRtcConnectionConnecting);
        if (interactive) show_connection_status_window_ = true;

        if (!props->peer_) {
          props->join_error_ = "对等连接失败";
          props->connection_status_ = MiniRtcConnectionFailed;
          LOG_INFO("Create peer instance failed");
          return -1;
        }

        MiniRtcSetIceFailureCallback(props->peer_, PeerEventHandler::OnIceFailure);
        MiniRtcSetDiagnosticDirectory(props->peer_, DiagnosticDirectory().c_str());
        if (mode.FilesOnly()) {
          RegisterFileStreams(props->peer_);
        } else {
          system_audio::Register(props->peer_, props->audio_label_.c_str());
          MiniRtcAddAudioStream(props->peer_, kMicrophoneStream);
          MiniRtcAddDataStream(props->peer_, props->data_label_.c_str(), false);
          MiniRtcAddDataStream(props->peer_, props->mouse_label_.c_str(), true);
          MiniRtcAddDataStream(props->peer_, kCursorImageStream, true);
          MiniRtcAddDataStream(props->peer_, props->keyboard_label_.c_str(), true);
          MiniRtcAddDataStream(props->peer_, props->control_data_label_.c_str(), true);
          MiniRtcAddDataStream(props->peer_, props->file_label_.c_str(), true);
          MiniRtcAddDataStream(props->peer_, props->file_feedback_label_.c_str(), true);
          MiniRtcAddDataStream(props->peer_, props->clipboard_label_.c_str(), true);
          MiniRtcAddDataStream(props->peer_, kClipboardFilesStream, true);
        }

        props->connection_status_.store(MiniRtcConnectionConnecting);

        peer_to_init = props->peer_;
        local_id = props->local_id_;
      }
    }

    if (peer_to_init) {
      LOG_INFO("Create peer instance successful");
      LOG_DEBUG("Local peer id: [{}]", local_id);
      if (MiniRtcInit(peer_to_init) != 0) {
        LOG_ERROR("Failed to initialize viewer signaling");
        if (auto session = FindRemoteSession(remote_id)) CloseRemoteSession(session);
        return -1;
      }
      LOG_INFO("Peer initialization finished");
    }
  }

  auto props = FindRemoteSession(remote_id);
  if (!props || props->closing_) return -1;
  if (mode.FilesOnly()) {
    // A wall connection may have won the race with a presence probe. In that
    // case reuse it without promoting it to an interactive stream.
    if (props->view_only_ || props->recovery_from_) return -1;
    props->open_files_pending_ = true;
  } else if (props->FilesOnly()) {
    return -1;
  } else if (background) {
    // This also covers reusing a foreground connection that is awaiting auth.
    props->wall_managed_ = true;
    MuteRemoteAudio(props);
  } else {
    props->stream_window_open_ = true;
  }
  if (!props->connection_established_) {
    if (interactive) show_connection_status_window_ = true;

    if (props->join_attempt_) return 0;  // A duplicate click shares the original deadline.
    props->remember_password_ = remember_password;
    if (password != props->remote_password_) {
      strncpy(props->remote_password_, password ? password : "",
              sizeof(props->remote_password_) - 1);
      props->remote_password_[sizeof(props->remote_password_) - 1] = '\0';
    }

    // Ask locally before Join; an empty-password round trip is no longer needed.
    if (!props->connection_auth_.Begin(props->remote_password_)) {
      props->rejoin_ = false;
      return 0;
    }
    props->connection_status_.store(MiniRtcConnectionConnecting);
    const auto code = TemporaryPassword::Normalize(props->remote_password_);
    props->used_temporary_password_ = !code.empty();
    props->used_saved_password_ = !saved_password.empty();
    if (props->used_temporary_password_) props->remember_password_ = false;
    std::string remote_id_with_pwd = remote_id + "@" +
        (code.empty() ? std::string(props->remote_password_) : "invite:" + code);
    if (props->peer_) {
      static std::atomic<uint64_t> next_attempt{1};
      props->join_attempt_ = next_attempt.fetch_add(1, std::memory_order_relaxed);
      props->join_started_ = std::chrono::steady_clock::now();
      props->polling_join_ = true;
      props->rejoin_ = false;
      MiniRtcStartTrackedJoin(props->peer_, remote_id_with_pwd.c_str(), props->join_attempt_, 30000);
      PollIdJoin(props);
    }
  }

  return 0;
}
}  // namespace crossdesk
