#include "runtime/gui_runtime.h"
#ifdef _WIN32
#include "platform/windows/gui/application/device_registration.h"
#endif

#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <web_clipboard_protocol.h>
#include "localization.h"
#include "rd_log.h"
#ifdef _WIN32
#include "platform/single_instance.h"
#include "platform/windows/executable_path.h"
#include "platform/windows/input/windows_input_injector.h"
#include "platform/windows/service/autostart_control.h"
#include "service_host.h"
#include "unattended_config.h"
#endif
#if defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/headless/headless_console.h"
#endif

namespace crossdesk {

GuiRuntime::GuiRuntime()
    : clipboard_(*this), devices_(*this), transfers_(*this), settings_(*this),
      keyboard_(*this),
      remote_input_(
          [this](const std::string& id, const RemoteInputDispatcher::Input& action) {
#ifdef _WIN32
            ScopedUserDesktopInputThread input_thread;
#endif
            const auto result = ApplyRemoteInput(id, action);
#ifndef __OHOS__
            if (result == InputOutcome::applied &&
                (action.focus_request || action.type == ControlType::display_id ||
                 (action.type == ControlType::mouse && action.m.flag != MouseFlag::move) ||
                 (action.type == ControlType::touch_frame && (action.contacts.empty() ||
                   action.contacts.front().phase != TouchPhase::move))))
              QueueTextFocus(id, action);
#endif
            return result;
          },
          [this](const std::string& id) {
#ifdef _WIN32
            ScopedUserDesktopInputThread input_thread;
            locked_mouse_motion_.erase(id);
#endif
            const bool keys_released =
                keyboard_.ReleaseRemotePressedKeys(id, "input_queue_reset");
            const bool touch_released = devices_.ReleaseTouch(id);
            const bool mouse_released = devices_.ReleaseRemoteMouseButtons(id);
            std::lock_guard lock(remote_pointer_input_mutex_);
            last_remote_pointer_input_time_.erase(id);
            return keys_released && mouse_released && touch_released ? InputOutcome::applied
                                                   : InputOutcome::failed;
          },
          [](const std::string& id, int64_t queued_ms, int64_t execution_ms,
             InputOutcome outcome) {
            LOG_DEBUG("Remote input result for peer={}", id);
            LOG_WARN(
                "Remote input result: queue_ms={} execution_ms={} result={}",
                queued_ms, execution_ms, InputOutcomeName(outcome));
          },
          [this] { return devices_.ResetToInitialDisplay(); },
          [this](const std::string& id, unsigned mask) {
#ifdef _WIN32
            ScopedUserDesktopInputThread input_thread;
#endif
            return devices_.ReleaseRemoteMouseButtons(id, mask)
                       ? InputOutcome::applied : InputOutcome::failed;
          }) {}

GuiRuntime::~GuiRuntime() {
  {
    std::lock_guard lock(automation_mutex_);
    automation_closing_ = true;
    automation_tasks_.clear();
  }
  remote_input_.Stop();
  ReleaseVirtualDisplay();
#ifndef __OHOS__
  StopTextFocus();
#endif
#if _WIN32
  windows_rdp_handoff_allowed_->store(false, std::memory_order_relaxed);
  windows_rdp_handoff_connected_->store(false, std::memory_order_relaxed);
  if (windows_service_worker_) windows_service_worker_->Reset();
#endif
  clipboard_.Shutdown();
  lan_.reset();
  transfers_.Shutdown();
  WaitForSessionCleanup();
  RestoreHostDisplayResolutions(true);
}

void GuiRuntime::SendDragEscape(uint64_t revision) {
  RemoteAction escape{};
  escape.type = ControlType::keyboard;
  escape.k = {0x1b, 0x01, false, KeyFlag::key_down};
  escape.drag_escape = true;
  // A live display host can deduplicate this pair against hotplug cleanup.
  // Older hosts receive ordinary Escape edges, bypassing local key mappings.
  escape.display_revision = revision;
  SendRemoteInput(escape, 0, false, {}, InputSource::RemoteCommand);
  escape.k.flag = KeyFlag::key_up;
  SendRemoteInput(escape, 0, false, {}, InputSource::RemoteCommand);
}

void GuiRuntime::SendDisplayDrop(const RemoteAction& up) {
  // The last native move may have been coalesced with the release. Split
  // the pair only after the paste queue has accepted the whole gesture.
  auto endpoint = up;
  endpoint.m.flag = MouseFlag::move;
  SendRemoteInput(endpoint, 0, false, {}, InputSource::DragEndpoint);
  SendRemoteInput(up);
}

void GuiRuntime::SendRemoteInput(RemoteAction action, float wheel_delta, bool precise_scroll,
                                 const std::string& relay_target, InputSource input_source) {
  const bool mouse = action.type == ControlType::mouse;
  const bool absolute_move = mouse && action.m.flag == MouseFlag::move && !action.m.relative;
  const bool drag_endpoint = absolute_move && input_source == InputSource::DragEndpoint;
  if (mouse && input_source == InputSource::Physical &&
      keyboard_.DeferPointerForPaste(action, wheel_delta, precise_scroll)) return;
  const bool text = action.type == ControlType::text_input;
  const bool keyboard = action.type == ControlType::keyboard ||
                        action.type == ControlType::keyboard_state;
  if (!mouse && !keyboard && !text) return;
  const std::string& target_id = controlled_remote_id_;
  if (target_id.empty()) return;
  const bool group = gallery_group_control_id_ == target_id;
  if (keyboard && action.keyboard_relayed && group) return;
  if (!relay_target.empty() && (!text || group || relay_target != target_id)) return;
  const bool releasing =
      (mouse && IsMouseButtonUp(action.m.flag)) ||
      (action.type == ControlType::keyboard && action.k.flag == KeyFlag::key_up) ||
      (action.type == ControlType::keyboard_state && action.ks.pressed_count == 0 &&
       action.keyboard_locks.Empty());
  const auto available = [](const auto& props) {
    return props && !props->FilesOnly() && props->peer_ && !props->closing_ &&
           props->connection_status_ == MiniRtcConnectionConnected;
  };
  std::shared_lock lock(remote_sessions_mutex_);
  const auto source = remote_sessions_.find(target_id);
  if (source != remote_sessions_.end() && source->second && source->second->view_only_) return;
  // A lost leader must stop new input, but its followers still need key/button
  // releases before group control is cleared by the UI.
  if (!releasing &&
      (source == remote_sessions_.end() || !available(source->second)))
    return;
  const bool wheel = mouse && (action.m.flag == MouseFlag::wheel_vertical ||
                               action.m.flag == MouseFlag::wheel_horizontal);
  if (mouse && !wheel) action.pointer_sequence = ++pointer_sequence_;
  const bool map_keys = keyboard && input_source != InputSource::RemoteCommand;
  auto message = (mouse || map_keys) ? std::string{} : action.to_json();
  const bool swap_macos_ctrl_cmd =
      MacosModifierSwap::kSupported && map_keys && config_center_ &&
      config_center_->IsSwapMacosCtrlCmd();
  for (const auto& [id, props] : remote_sessions_) {
    if ((!group && id != target_id) || !available(props) || props->view_only_) continue;
    if (props->capture_state_ != RemoteSession::CaptureState::Live) continue;
    if (!relay_target.empty()) {
      // A commit already resolved by the first controller can arrive after
      // requesting physical keys. Only the original Windows host may receive it.
      std::lock_guard version_lock(props->remote_version_mutex_);
      if (!props->control_mouse_ || props->remote_platform_ != HostPlatform::Windows ||
          !props->supports_text_input_) continue;
    } else if (text && props->keyboard_layout_mode_ == KeyboardLayoutMode::Physical) {
      continue;
    }
    if (mouse && action.m.relative && !props->relative_mouse_supported_) continue;
    if (mouse && IsSideButton(action.m.flag) && !props->side_buttons_supported_) continue;
    if (wheel) {
      const bool vertical = action.m.flag == MouseFlag::wheel_vertical;
      const auto& device = props->device_preference_key_;
      bool invert = vertical && config_center_->IsWheelInverted(device);
      HostPlatform platform = HostPlatform::Unknown;
#if defined(__APPLE__) || defined(_WIN32)
      bool need_platform = !vertical;
#ifdef __APPLE__
      // Mac-to-Mac line events preserve the native magnitude on either axis.
      need_platform = need_platform || !precise_scroll;
#endif
      if (need_platform) {
        std::lock_guard version_lock(props->remote_version_mutex_);
        platform = props->remote_platform_;
      }
      // Positive X moves content right in winit, but scrolls the viewport right on Windows.
      if (!vertical) invert = platform == HostPlatform::Windows;
#endif
      const auto mode = ScrollAccumulator::SelectMode(
          precise_scroll, props->precise_wheel_supported_, platform);
      const bool precise = mode == ScrollAccumulator::Mode::Precise;
      const int amount = props->scroll_.Consume(vertical, invert ? -wheel_delta : wheel_delta,
          config_center_->GetWheelSensitivityPercent(device),
          ScrollAccumulator::Clock::now(), mode);
      if (amount == 0) continue;
      RemoteAction scaled{};
      scaled.type = ControlType::mouse;
      scaled.m = action.m;
      scaled.mouse_display = action.mouse_display;
      scaled.m.s = precise ? 0 : amount;
      scaled.m.wheel_delta = precise ? amount : 0;
      if (!props->displays_.Stamp(scaled)) continue;
      message = scaled.to_json();
    } else if (mouse) {
      auto input = action;
      if (!props->displays_.Stamp(input) ||
          (action.display_revision && action.display_revision != input.display_revision)) {
        // The last move may never have reached a now-retired display. Keep
        // the ordered up, without authorizing coordinates on its replacement.
        if (!releasing || input.mouse_display < 0) continue;
        input.binding = 0;
      }
      message = input.to_json();
    }
    if (map_keys) {
      // Map separately for every member of a group. Do not hold the metadata
      // mutex across transport calls, which may enter peer callbacks.
      std::vector<KeyboardMapper::Edge> edges;
      RemoteAction mapped{};
      mapped.type = action.type;
      mapped.keyboard_relayed = action.keyboard_relayed;
      {
        std::lock_guard version_lock(props->remote_version_mutex_);
        const bool swap = swap_macos_ctrl_cmd && MacosModifierSwap::AppliesTo(props->remote_platform_);
        if (action.type == ControlType::keyboard_state) {
          mapped.ks = action.ks;
          props->key_mapper_.Reconcile(mapped.ks, props->key_profile_, swap);
          // Focus can precede host information. Only Windows acts on the
          // optional snapshot. Respect independent lock mappings per peer.
          if (!action.keyboard_locks.Empty() &&
              (props->remote_platform_ == HostPlatform::Windows ||
               props->remote_platform_ == HostPlatform::Unknown)) {
            mapped.keyboard_locks = action.keyboard_locks;
            for (const auto& rule : props->key_profile_.rules) {
              if (!rule.enabled) continue;
              for (int vk : {rule.from.key, rule.to.key}) {
                if (vk == kVkCapsLock) mapped.keyboard_locks.caps.reset();
                if (vk == kVkNumLock) mapped.keyboard_locks.num.reset();
                if (vk == kVkScrollLock) mapped.keyboard_locks.scroll.reset();
              }
            }
          }
        } else {
          const auto& k = action.k;
          edges = props->key_mapper_.Apply({k.key_value, k.scan_code, k.extended},
              k.flag == KeyFlag::key_down, props->key_profile_, swap);
        }
      }
      auto& legacy = props->legacy_display_input_;
      const bool use_legacy = legacy.Target() >= 0 && !props->display_input_supported_;
      if (use_legacy && !focus_on_stream_window_ && !releasing)
        legacy.Select(props->peer_, props->selected_display_);
      const auto send = [&mapped, &legacy, use_legacy, &session = *props] {
        const auto bytes = mapped.to_json();
        const int result = use_legacy ? legacy.Send(session.peer_, bytes, false, false)
            : MiniRtcSendReliableDataFrame(session.peer_, bytes.data(), bytes.size(),
                                           session.keyboard_label_.c_str());
        if (result != 0) LOG_WARN("Send remote keyboard input failed, ret={}", result);
      };
      if (action.type == ControlType::keyboard_state) send();
      for (const auto& [key, down] : edges) {
#ifdef _WIN32
        // Count only a forwarded physical press, after repeat suppression
        // and key mapping. Window events already changed the Windows toggle.
        if (down && key.key_value == kVkCapsLock && action.k.key_value == kVkCapsLock) {
          if (keyboard_capturer_is_started_ && !keyboard_capturer_uses_window_events_)
            props->caps_lock_.effective = !props->caps_lock_.effective;
          else
            props->caps_lock_.Resolve((GetKeyState(VK_CAPITAL) & 1) != 0, false);
        }
#endif
        mapped.k = {key.key_value, key.scan_code, key.extended, down ? key_down : key_up};
        send();
      }
      continue;
    }
    const auto& payload = message;
    if (mouse) {
      std::lock_guard cursor_lock(props->remote_cursor_state_mutex_);
      props->cursor_presentation_.NoteInput(SDL_GetTicks());
    }
    // A drag endpoint must precede its button-up even when the last native
    // move was coalesced. Keep both on the same reliable channel.
    const bool replaceable_move = absolute_move && !drag_endpoint;
    auto& legacy = props->legacy_display_input_;
    if (legacy.Target() >= 0 && !props->display_input_supported_) {
      // DeskHub shows the main stream, including when a group follower
      // previously had a detached window in the foreground.
      if (!focus_on_stream_window_ && !releasing) legacy.Select(props->peer_, props->selected_display_);
      // Older X11 and macOS hosts scroll at the current pointer location.
      if (wheel && !action.m.relative) {
        RemoteAction position{};
        position.type = ControlType::mouse;
        position.m.flag = MouseFlag::move;
        position.m.x = action.m.x;
        position.m.y = action.m.y;
        position.pointer_sequence = ++pointer_sequence_;
        if (legacy.Send(props->peer_, position.to_json(), false, true) != 0) continue;
      }
      legacy.Send(props->peer_, payload, text, replaceable_move);
      continue;
    }
    const int result = replaceable_move
        ? MiniRtcSendDataFrame(props->peer_, payload.data(), payload.size(),
                        props->data_label_.c_str())
        : MiniRtcSendReliableDataFrame(
              props->peer_, payload.data(), payload.size(),
              props->keyboard_label_.c_str());
    if (result != 0) LOG_WARN("Send remote input failed, ret={}", result);
    if (result == 0 && mouse && !action.m.relative && !releasing) {
      // Shape-only feedback deliberately omits coordinates while we drive the
      // pointer. Move its local display/position together until the host echoes it.
      std::lock_guard lock(props->remote_cursor_state_mutex_);
      auto& state = props->remote_cursor_state_;
      state.display_id = action.mouse_display >= 0 ? action.mouse_display : props->selected_display_.load();
      state.x = action.m.x;
      state.y = action.m.y;
      state.position_valid = true;
    }
  }
}

#ifdef _WIN32
namespace {
bool StartSharedHostService(bool offer_repair, int language, std::string& error) {
  error.clear();
  const auto service = platform::SiblingExecutablePath(L"crossdesk_service.exe");
  DWORD query_error = ERROR_SUCCESS;
  switch (QueryCrossDeskServiceRegistration(service.wstring(), &query_error)) {
    case ServiceRegistrationState::current:
      if (StartAndWaitForCrossDeskService()) return true;
      error = localization::windows_shared_service_start_failed[language];
      return false;
    case ServiceRegistrationState::query_failed:
      error = localization::windows_shared_service_query_failed[language];
      if (const auto pos = error.find("{0}"); pos != std::string::npos)
        error.replace(pos, 3, std::to_string(query_error));
      return false;
    case ServiceRegistrationState::not_installed:
    case ServiceRegistrationState::repair_required:
      break;
  }
  if (offer_repair && !service.empty()) {
    const auto prompt = localization::WindowsText(localization::windows_shared_service_prompt[language]) +
                        L"\n\n" + service.wstring();
    const int choice = MessageBoxW(nullptr, prompt.c_str(), L"CrossDesk",
                                   MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION | MB_SETFOREGROUND);
    if (choice == IDYES) {
      platform::SingleInstanceGuard command;
      std::string diagnostic;
      const auto result = command.TryAcquire(platform::InstanceRole::kServiceCli, diagnostic);
      if (result != platform::InstanceResult::kAcquired) {
        if (!diagnostic.empty()) LOG_ERROR("Cannot acquire service configuration lock: {}", diagnostic);
        error = result == platform::InstanceResult::kAlreadyRunning
                    ? localization::windows_shared_service_busy[language]
                    : localization::windows_shared_service_lock_failed[language];
        return false;
      }
      if (RepairCrossDeskService(service.wstring())) return true;
      error = localization::windows_shared_service_repair_failed[language];
    } else if (choice == IDNO) {
      error = localization::windows_shared_service_cancelled[language];
    }
  }
  if (!error.empty()) error += "\n";
  error += localization::windows_shared_service_repair_hint[language] + "\nCrossDesk.exe --service-repair";
  return false;
}
}  // namespace

bool GuiRuntime::SetGuiAutostart(bool enabled, std::string& error) {
  // Saving unrelated preferences does not require reprovisioning an active
  // host. Enabling IP access separately already prepares the machine profile.
  if (enabled && SupportsServiceAutostart() && config_center_->IsIpDirectEnabled() &&
      (!shared_identity_ || !ServiceAutostartMatches(true)) &&
      !PrepareUnattendedLan()) {
    error = lan_error_;
    return false;
  }
  if (!enabled || shared_identity_ || !SupportsServiceAutostart())
    return config_center_->SetAutostart(enabled, error) == 0;
  if (settings_.Save() != 0) {
    error = "Cannot save local settings";
    return false;
  }

  std::unique_ptr<SharedHostIdentity> identity;
  const auto attach = [&](std::string& reason) {
    if (peer_) {
      CloseConnectionPeer();
      WaitForSessionCleanup();
    }
    bool retryable = false;
    identity = SharedHostIdentity::AttachGui(path_manager_->GetCachePath(),
        path_manager_->GetConfigPath() / "trusted-devices", false, reason, retryable);
    return identity != nullptr;
  };
  if (config_center_->SetAutostart(true, error, attach) != 0) return false;
  shared_identity_ = std::move(identity);
  managed_host_frontend_ = true;
  return true;
}

bool GuiRuntime::AttachExistingGuiIdentity(bool interactive, std::string& error) {
  const int language = static_cast<int>(config_center_->GetLanguage());
  const auto cache = path_manager_->GetCachePath();
  const auto trusted = path_manager_->GetConfigPath() / "trusted-devices";
  std::unique_ptr<SharedHostIdentity> identity;
  constexpr unsigned max_retries = 3;
  for (unsigned attempt = 0;; ++attempt) {
    bool retryable = false;
    if (!identity) {
      identity = SharedHostIdentity::AttachGui(cache, trusted, true,
                                              error, retryable);
    }
    if (identity) {
      if (config_center_->ApplySharedHostConfig(identity->HostConfig(), &retryable, true) == 0) {
        break;
      }
      error = retryable ? localization::windows_shared_config_save_failed[language]
                        : localization::windows_shared_config_invalid[language];
    }
    if (!retryable || attempt == max_retries) {
      LOG_ERROR("Cannot load the machine identity: {}", error);
      // AttachGui can return internal exceptions. Keep the details in the log.
      if (!identity) error = localization::windows_shared_identity_load_failed[language];
      return false;
    }
    // Keep the GUI attached while retrying a config save. A process restart
    // would lose both the claim and the retry budget.
    std::this_thread::sleep_for(std::chrono::milliseconds(250u << attempt));
  }
  if (identity->OwnsRegistration()) {
    // The GUI owns RTC, but the installed service still assists secure desktops.
    // The standalone marker prevents the service from launching a second ID host.
    const auto service = platform::SiblingExecutablePath(L"crossdesk_service.exe");
    if (QueryCrossDeskServiceRegistration(service.wstring()) == ServiceRegistrationState::current &&
        !StartAndWaitForCrossDeskService())
      LOG_WARN("Desktop started without Windows secure desktop service assistance");
    shared_identity_ = std::move(identity);
    LOG_INFO("Manual desktop owns shared device registration");
    return true;
  }
  // Another owner holds the network lease, or unattended access is armed.
  // Never start a second registration if the frontend cannot attach.
  if (!StartSharedHostService(interactive, language, error)) {
    LOG_ERROR("Cannot attach to the shared host: {}", error);
    return false;
  }
  shared_identity_ = std::move(identity);
  managed_host_frontend_ = true;
  return true;
}
#endif

bool GuiRuntime::PublishSharedIdentity(bool include_config) {
#ifdef _WIN32
  if (managed_host_frontend_) {
    if (!include_config) return true;
    pending_local_config_ =
        {{"op", "config"}, {"config", config_center_->ExportSharedHostConfig()},
         {"keep_lan_policy", reconcile_host_lan_policy_},
         {"privacy_on_connect", config_center_->IsEnablePrivacyScreen()},
         {"privacy_display_off", config_center_->GetPrivacyScreenMode() == PrivacyScreenMode::display_off},
         {"request", ++next_local_config_request_}};
    local_config_sent_ = false;
    return true;  // Tick sends after startup/reattachment; errors return to the UI.
  }
  if (shared_identity_) {
    local_host_profile_dirty_ = true;
    std::string error;
    if (!shared_identity_->Publish(include_config ? config_center_->ExportSharedHostConfig()
                                                 : std::string{}, error)) {
      LOG_ERROR("Cannot synchronize the shared device identity: {}", error);
      return false;
    }
  }
#else
  (void)include_config;
#endif
  return true;
}

std::string GuiRuntime::DiagnosticDirectory() const {
  auto directory = path_manager_->GetConfigPath() / "diagnostics";
#ifdef _WIN32
  if (shared_identity_) directory = UnattendedDataPath() / "diagnostics";
#endif
  const auto utf8 = directory.u8string();
  return {utf8.begin(), utf8.end()};
}

bool GuiRuntime::UsesHostMirror(const std::string& id) const {
#ifdef _WIN32
  if (managed_host_frontend_ && !id.starts_with("lan/")) {
    std::lock_guard lock(endpoint_mutex_);
    return !endpoint_routes_.contains(id);
  }
#endif
  return false;
}

#ifdef _WIN32
int GuiRuntime::StartDeviceRegistration(const std::string& diagnostics, const std::string& announcements) {
  auto registration = std::make_shared<DeviceRegistration>(*this);
  registration_.store(registration);
  const int result = registration->Start(diagnostics, announcements);
  if (result != 0) registration_.store(nullptr);
  return result;
}
#endif

bool GuiRuntime::ApplyConnectionParams(const MiniRtcConnectionParams& params) {
  if (peer_ && PeerUpdateConnectionParams(peer_, params) != 0) return false;
#ifdef _WIN32
  // A prepared endpoint already has a settings snapshot. Active negotiations
  // retain their codec and transport until the next connection.
  for (const auto& [id, events] : endpoint_peers_)
    if (!events->endpoint_started_ &&
        MiniRtcUpdateConnectionParams(events->BoundPeer(nullptr), &params) != 0) return false;
#endif
  preferred_video_codec_ = params.video_codec;
  params_.hardware_acceleration = params.hardware_acceleration;
  params_.turn_mode = params.turn_mode;
  params_.desktop_encoding_mode = params.desktop_encoding_mode;
  return true;
}

void GuiRuntime::HideDeviceIdentity() {
  client_id_[0] = password_saved_[0] = 0;
  signal_connected_ = false;
  signal_status_ = MiniRtcSignalClosed;
  device_presence_cache_.SetSignalConnected(false);
#if defined(__linux__) && !defined(__OHOS__)
  HeadlessConsole::Instance().SetIdentity("");
#endif
}

bool GuiRuntime::UpdateNetworkTime() {
  // A local host pipe must remain available even without internet access.
  // Never send independent UDP queries in IP-only mode or through a proxy policy.
  const bool enabled = config_center_->IsRoughtimeEnabled() && IdConnectionsAllowed() &&
                       config_center_->GetProxySettings().mode == ProxyMode::Off;
  network_time_ = roughtime_.Poll(enabled);
  return !enabled || network_time_ == NetworkTimeStatus::Ready;
}

int GuiRuntime::CreateConnectionPeer() {
#if defined(__linux__) && !defined(__OHOS__)
  // The service still owns this device ID until the login viewers leave.
  if (x11_desktop_) return 0;
#endif
  if (!managed_host_frontend_ && server_switching_) return 0;
  // A managed GUI uses the service registration for its cloud endpoint.
  if (!managed_host_frontend_ && !IdConnectionsAllowed()) return 0;
  if (!managed_host_frontend_ && !config_center_->HasValidSignalingProxy()) {
    signal_status_ = MiniRtcSignalFailed;
    return -1;
  }
  if (!UpdateNetworkTime() && !managed_host_frontend_) return 0;
  // Tick retries after the old peer's leave notification and socket shutdown.
  if (connection_peer_cleanup_.valid()) return 0;
  const auto server = config_center_->ActiveServer();
  if (!managed_host_frontend_ && config_center_->IsSelfHosted() &&
      (!SignalServer::Parse(server.host, server.port) ||
       (settings_.ActiveIdentity().empty() && (!settings_.UnassignedIdentity().empty() ||
                                               settings_.HasPendingPasswordChange())))) {
    HideDeviceIdentity();
    return 0;
  }
  {
    std::unique_lock lock(remote_sessions_mutex_);
    peer_events_ = std::make_shared<PeerEventHandler>(*this, unattended_host_ ? nullptr : thumbnail_);
    peer_events_->BindRegistration(server.Key(), ++registration_generation_);
  }
  params_.use_cfg_file = false;

  std::string signal_server_ip;
  int signal_server_port;

  if (config_center_->IsSelfHosted()) {
    signal_server_ip = config_center_->GetSignalServerHost();
    signal_server_port = config_center_->GetSignalServerPort();

    const bool use_cached_id = settings_.LoadCachedSelfHostedIdentity();
    if (use_cached_id && strlen(self_hosted_id_) > 0) {
      memset(&self_hosted_user_id_, 0, sizeof(self_hosted_user_id_));
      strncpy(self_hosted_user_id_, self_hosted_id_,
              sizeof(self_hosted_user_id_) - 1);
      self_hosted_user_id_[sizeof(self_hosted_user_id_) - 1] = '\0';
      params_.user_id = self_hosted_user_id_;
    } else {
      memset(&self_hosted_user_id_, 0, sizeof(self_hosted_user_id_));
      params_.user_id = self_hosted_user_id_;
      LOG_INFO(
          "Using empty id for self-hosted server, server will assign new id");
    }
  } else {
    signal_server_ip = config_center_->GetDefaultServerHost();
    signal_server_port = config_center_->GetDefaultSignalServerPort();
    settings_.ActivateCachedPublicIdentity();
    params_.user_id = client_id_with_password_;
  }

  const bool self_hosted = config_center_->IsSelfHosted();
  const std::string pending_identity =
      settings_.PendingPasswordChangeIdentity(
          self_hosted, signal_server_ip, signal_server_port);
  bool try_pending_identity = false;
  {
    std::lock_guard<std::mutex> lock(password_change_mutex_);
    if (pending_identity.empty()) {
      credential_recovery_in_progress_ = false;
      credential_recovery_attempt_pending_ = false;
      credential_recovery_action_ = CredentialRecoveryAction::Idle;
    } else if (!credential_recovery_in_progress_) {
      credential_recovery_in_progress_ = true;
      credential_recovery_attempt_pending_ = true;
      LOG_INFO("Recovering an interrupted password change");
    }
    try_pending_identity = credential_recovery_in_progress_ &&
                           credential_recovery_attempt_pending_ &&
                           !pending_identity.empty();
  }

  const char *active_identity =
      self_hosted ? self_hosted_user_id_ : client_id_with_password_;
#if defined(__linux__) && !defined(__OHOS__)
  // Publish the committed identity; an unconfirmed recovery credential must
  // not be advertised as the current connection password.
  HeadlessConsole::Instance().SetIdentity(active_identity);
#endif
  const std::string login_identity =
      try_pending_identity ? pending_identity : std::string(active_identity);
  std::memset(connection_login_identity_, 0,
              sizeof(connection_login_identity_));
  std::strncpy(connection_login_identity_, login_identity.c_str(),
               sizeof(connection_login_identity_) - 1);
  params_.user_id = connection_login_identity_;

  // self hosted server config
  strncpy(signal_server_ip_self_, config_center_->GetSignalServerHost().c_str(),
          sizeof(signal_server_ip_self_) - 1);
  signal_server_ip_self_[sizeof(signal_server_ip_self_) - 1] = '\0';
  int signal_port = config_center_->GetSignalServerPort();
  if (signal_port > 0) {
    strncpy(signal_server_port_self_, std::to_string(signal_port).c_str(),
            sizeof(signal_server_port_self_) - 1);
    signal_server_port_self_[sizeof(signal_server_port_self_) - 1] = '\0';
  } else {
    signal_server_port_self_[0] = '\0';
  }
  // peer config
  strncpy((char *)params_.signal_server_ip, signal_server_ip.c_str(),
          sizeof(params_.signal_server_ip) - 1);
  params_.signal_server_ip[sizeof(params_.signal_server_ip) - 1] = '\0';
  params_.signal_server_port = signal_server_port;
  // MiniRTC selects the available hardware backend and falls back to software.
  params_.hardware_acceleration = true;
#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__)) || defined(__APPLE__)
  // Retain decoder textures or pooled planes for presentation. Snapshots and
  // renderers without native interop can still request packed CPU NV12.
  params_.native_video_output = true;
#else
  params_.native_video_output = false;
#endif
  preferred_video_codec_ = config_center_->GetPreferredVideoCodec();
  params_.turn_mode = static_cast<MiniRtcTurnMode>(config_center_->GetTurnMode());
  params_.direct_start_bitrate_bps = config_center_->GetDirectStartBitrateBps();
  params_.relay_start_bitrate_bps = config_center_->GetRelayStartBitrateBps();
  params_.disable_receiver_padding_probing =
      config_center_->IsReceiverPaddingProbingDisabled();
  params_.enable_srtp = config_center_->IsEnableSrtp();
  params_.desktop_encoding_mode = config_center_->GetDesktopEncodingMode();
  params_.video_content_type = MiniRtcVideoContentTypeScreenContent;
  // Bootstrap outgoing media with fixed defaults. Live overrides come only
  // from the authorized controller and apply to its connection on this host.
  params_.video_quality = MiniRtcVideoQualityHigh;
  params_.video_frame_rate = 60;
  params_.video_degradation_preference =
      MiniRtcVideoDegradationPreferenceMaintainResolution;
  params_.on_receive_video_buffer = nullptr;
  params_.on_receive_audio_buffer = PeerEventHandler::OnReceiveAudioBuffer;
  params_.on_receive_data_buffer = PeerEventHandler::OnReceiveDataBuffer;

  params_.on_signal_status = PeerEventHandler::OnSignalStatus;
  params_.on_signal_message = PeerEventHandler::OnSignalMessage;
  params_.on_signal_exchange = PeerEventHandler::OnSignalExchange;
  params_.on_connection_status = PeerEventHandler::OnConnectionStatus;
  params_.enable_renegotiation = true;
  params_.on_renegotiation = PeerEventHandler::OnRenegotiation;
  params_.on_net_status_report = PeerEventHandler::OnNetStatusReport;

  params_.user_data = peer_events_.get();

  // The previous peer may have left a terminal status behind. Reset it before
  // Init() starts emitting callbacks for the newly selected server.
  signal_connected_ = false;
  device_presence_cache_.SetSignalConnected(false);
  need_to_send_recent_connections_ = true;
  signal_status_ = MiniRtcSignalConnecting;

  // Complete slow headless display setup before connecting to signaling.
#ifdef _WIN32
  if (unattended_host_) {
    if (devices_.EnsureCaptureReady() != 0) return -1;
    const auto cache = (path_manager_->GetCachePath() / "announcement_catalog").u8string();
    const int result = StartDeviceRegistration(DiagnosticDirectory(), {cache.begin(), cache.end()});
    if (result == 0) AnnounceEndpoint();
    return result;
  }
#endif
  {
    std::unique_lock lock(remote_sessions_mutex_);
    peer_ = config_center_->CreateIdPeer(&params_, dll_log_path_.c_str(), preferred_video_codec_);
    // Keep local settings/repair available when the managed host's proxy is invalid.
#ifdef _WIN32
    endpoint_transport_configured_ = peer_ != nullptr;
    if (!peer_ && managed_host_frontend_)
      peer_ = MiniRtcCreatePeerWithVideoCodec(&params_, dll_log_path_.c_str(), preferred_video_codec_);
#endif
  }
  if (peer_) {
#if CROSSDESK_HAS_DEVICE_CLI
    // One-shot device management needs signaling only. Never initialize
    // capture or accept a remote session from a CLI process.
    if (device_cli_only_) {
      return MiniRtcInitRegistration(peer_, [](const MiniRtcSessionSignal*, void*) { return -1; });
    }
#endif
    LOG_INFO("Create peer instance successful");
    LOG_DEBUG("Local client id: [{}]", client_id_);
#ifdef _WIN32
    if (managed_host_frontend_) {
      if (!local_host_) local_host_ = std::make_shared<LocalHostChannel>(false);
      std::weak_ptr<LocalHostChannel> channel = local_host_;
      initialized_endpoint_device_.clear();
      BindLocalPeer(peer_, [this](const std::string& id) { return UsesHostMirror(id); },
                    [this, channel](nlohmann::json message) {
        if (message.contains("id")) {
          std::lock_guard lock(local_host_state_mutex_);
          const auto found = mirrored_controllers_.find(message.at("id").get<std::string>());
          if (found == mirrored_controllers_.end()) return false;
          message["epoch"] = found->second;
        }
        const auto connection = channel.lock();
        return connection && connection->Send(message);
      }, {});
      SendLocalHostHello();
      LOG_INFO("GUI waiting for persistent host status");
      return 0;
    }
#endif

    // An incoming connection snapshots the stream names as soon as signaling
    // starts. Register them before Init can deliver the first join.
    devices_.EnsureCaptureReady();
    RegisterStreams(peer_, std::max<size_t>(1, devices_.DisplayStreamCount()));
    MiniRtcAddDataStream(peer_, web_clipboard::kStream, true);
    MiniRtcSetDiagnosticDirectory(peer_, DiagnosticDirectory().c_str());
    const auto announcement_cache = path_manager_->GetCachePath() / "announcement_catalog";
    const auto utf8 = announcement_cache.u8string();
    MiniRtcSetAnnouncementCacheDirectory(peer_, std::string(utf8.begin(), utf8.end()).c_str());
    const int ret = MiniRtcInit(peer_);
    if (ret == 0) {
      LOG_INFO("Peer initialization finished");
    } else {
      CloseConnectionPeer();
      signal_status_ = MiniRtcSignalFailed;
    }
    return ret;
  }
  LOG_ERROR("Create peer instance failed");
  return -1;
}

void GuiRuntime::ReloadRecentConnections() {
  int ret = thumbnail_->LoadThumbnail(recent_connections_);
  if (!ret) {
    LOG_INFO("Load recent connection thumbnails");
  }
  reload_recent_connections_ = false;

  recent_connection_ids_.clear();
  for (const auto &conn : recent_connections_) {
    if (conn.second.controller_id.empty() && conn.second.lan.address.empty())
      recent_connection_ids_.push_back(conn.first);
  }
  need_to_send_recent_connections_ = true;
}

void GuiRuntime::QueueIncomingHistory(const IncomingHistory& history) {
  // Called under connection_status_mutex_. Several simultaneous LAN sessions
  // can originate from one IP address. Only the latest admission owns its row.
  auto& pending = pending_controller_history_[{history.store, history.record.remote_id}];
  if (pending.generation <= history.generation) pending = history;
}

void GuiRuntime::FlushIncomingHistory() {
  decltype(pending_controller_history_) pending;
  {
    std::unique_lock lock(connection_status_mutex_);
    pending.swap(pending_controller_history_);
  }
  for (const auto& [_, history] : pending) {
    if (history.store->SaveIncomingConnection(history.record, history.generation) != 0)
      LOG_ERROR("Failed to save incoming connection");
    else if (history.store == thumbnail_)
      reload_recent_connections_ = true;
  }
}

void GuiRuntime::HandleRecentConnections() {
  FlushIncomingHistory();
  if (thumbnail_ && session_cleanup_tasks_.empty()) {
    std::vector<std::shared_ptr<RemoteSession>> sessions;
    {
      std::shared_lock lock(remote_sessions_mutex_);
      for (const auto& [_, props] : remote_sessions_)
        if (props && !props->closing_ && props->was_connected_ &&
            props->recent_connection_dirty_.exchange(false))
          sessions.push_back(props);
    }
    for (const auto& props : sessions) {
      std::string host_name;
      HostPlatform platform;
      {
        std::lock_guard lock(props->remote_version_mutex_);
        host_name = props->remote_host_name_;
        platform = props->recent_platform_;
      }
      // Record a successful connection before a preview or host info arrives.
      // The close path still updates its final thumbnail. Remember password
      // controls only credential storage, not whether this device is listed.
      const auto direct = props->lan_session_;
      const Thumbnail::LanTarget target =
          direct ? Thumbnail::LanTarget{direct->target.address,
                                        direct->target.port,
                                        direct->channel->peer_fingerprint}
                 : Thumbnail::LanTarget{};
      const auto& record_id = props->DeviceRecordId();
      if (props->history_store_ && props->history_store_->SaveToThumbnail(
              nullptr, 0, 0, record_id, host_name,
              props->remember_password_ ? props->remote_password_ : "",
              platform, direct ? &target : nullptr, props->history_generation_,
              props->history_password_revision_, props->used_temporary_password_,
              &props->password_save_failed_) == 0)
        reload_recent_connections_ = true;
      else
        LOG_ERROR("Failed to save recent connection");
      if (props->password_save_failed_ && !props->stream_window_open_ &&
          !props->password_save_warning_shown_) {
        password_save_warning_ = true;
        props->password_save_warning_shown_ = true;
      }
    }
  }
  if (session_cleanup_tasks_.empty() && reload_recent_connections_ && thumbnail_) {
    uint32_t now_time = SDL_GetTicks();
    if (now_time - recent_connection_image_save_time_ >= 50) {
      ReloadRecentConnections();
    }
  }
}
} // namespace crossdesk
