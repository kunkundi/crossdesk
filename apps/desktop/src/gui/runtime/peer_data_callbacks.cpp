#include <SDL3/SDL_timer.h>

#include "runtime/peer_event_handler.h"

#include <app_version.h>
#include <remote_action.h>
#include <stream_names.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "device_controller.h"
#include "file_transfer.h"
#include "localization.h"
#include "filesystem_utf8.h"
#include "platform.h"
#include "rd_log.h"
#include "runtime/gui_runtime.h"
#include "screen_capturer.h"
#include "web_clipboard_protocol.h"
#if defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/x11_greeter.h"
#endif
#ifdef __OHOS__
#include "platform/harmony/input/system_shortcuts.h"
#endif

#if _WIN32
#include "desktop_transition_policy.h"
#include "platform/windows/input/windows_input_injector.h"
#include "interactive_desktop.h"
#include "platform/windows/input/absolute_mouse_coordinates.h"
#include "service_host.h"
#endif

namespace crossdesk {

namespace {
#if _WIN32
bool BuildAbsoluteMousePosition(const std::vector<DisplayInfo>& displays,
                                int display_index, float normalized_x,
                                float normalized_y, POINT& point) {
  if (display_index < 0 || display_index >= static_cast<int>(displays.size()) ||
      !std::isfinite(normalized_x) || !std::isfinite(normalized_y))
    return false;

  const auto bounds = GetWindowsInputDisplayBounds(displays[display_index]);
  if (!bounds) return false;
  point.x = MouseDisplayCoordinate(normalized_x, bounds->left, bounds->right - bounds->left);
  point.y = MouseDisplayCoordinate(normalized_y, bounds->top, bounds->bottom - bounds->top);
  return true;
}

#endif

} // namespace

bool PeerEventHandler::QueueEarlyData(const char* data, size_t size,
                                      const char* label, size_t label_size) {
  if (!direct_bound_) return false;
  auto session = direct_.lock();
  if (!session || session->closing || session->failed) return true;
  std::lock_guard lock(early_data_mutex_);
  if (session->authorized) return false;
  // Keep bounded reliable metadata until the manager commits Connected. Mouse,
  // keyboard, clipboard and files never enter this pre-authorization queue.
  if (std::string_view(label, label_size) != owner_.control_data_label_)
    return true;
  // A display mode list can exceed the per-frame limit. Keep the total queue
  // bounded and only allow that exception for HostInfo.
  if (early_data_.size() >= 16 || size > 65536 - early_data_bytes_ ||
      (size > 8192 && GuiRuntime::ParseLargeHostInfo(data, size).is_null())) {
    session->failed = true;
    return true;
  }
  early_data_bytes_ += size;
  early_data_.emplace_back(data, size);
  return true;
}
void PeerEventHandler::FlushEarlyData() {
  std::vector<std::string> queued;
  {
    std::lock_guard lock(early_data_mutex_);
    queued.swap(early_data_);
    early_data_bytes_ = 0;
  }
  const auto session = direct_.lock();
  if (!session || !session->DataAllowed()) return;
  const auto& label = owner_.control_data_label_;
  for (const auto& data : queued)
    OnReceiveDataBuffer(data.data(), data.size(), session->remote_id.data(),
                        session->remote_id.size(), label.data(), label.size(),
                        this);
}

void PeerEventHandler::OnReceiveDataBuffer(
    const char *data, size_t size, const char *user_id, size_t user_id_size,
    const char *src_id, size_t src_id_size, void *user_data) {
  auto *handler = static_cast<PeerEventHandler *>(user_data);
  if (!handler) return;
  auto callback = handler->EnterCallback();
  if (!callback || handler->QueueEarlyData(data, size, src_id, src_id_size) ||
      !handler->DataAllowed())
    return;
  GuiRuntime* runtime = &handler->owner_;

  std::string source_id = std::string(src_id, src_id_size);
  const auto remote_id = handler->ConnectionKey(user_id, user_id_size);
  const auto viewer = runtime->FindRemoteSession(remote_id);
  if (viewer && viewer->peer_events_.get() != handler) return;
  // The file and ACK handlers are identical for both purposes. Keep the
  // connection registry and JSON parser off their per-chunk path.
  const bool file_channel = source_id == runtime->file_label_ ||
                            source_id == runtime->file_feedback_label_;
  bool files_only = false;
  if (!file_channel) {
    if (viewer) files_only = viewer->FilesOnly();
    else if (auto direct = handler->direct_.lock()) files_only = direct->files_only;
    else files_only = runtime->IsFileController(remote_id);
  }
  if (files_only) {
    if (source_id != runtime->control_data_label_ || !data || size > 65536) return;
    const auto message = nlohmann::json::parse(data, data + size, nullptr, false);
    if (!message.is_object()) return;
    const auto type = message.value("type", nlohmann::json{});
    if (type != static_cast<int>(ControlType::host_infomation) && type != "file_browser" &&
        type != "device_trust_challenge" && type != "device_trust_proof" &&
        type != "device_trust_rejected") return;
    if (type == "file_browser" && (message.value("op", nlohmann::json{}) == "drag_sources" ||
        message.value("op", nlohmann::json{}) == "drop_directory")) return;
  }
  if (source_id == runtime->control_data_label_ &&
      runtime->HandleDeviceTrustMessage(remote_id, handler, data, size)) return;
  if (viewer && size) viewer->stream_liveness_.Received();
#ifdef _WIN32
  if (!viewer && IsFilePayload(source_id, data, size))
    runtime->CountEndpointPayload(remote_id, handler->endpoint_epoch_, false, false, size);
#endif
  if (!viewer) {
    const bool trusted = runtime->TrustedControllerAllowed(remote_id);
#ifdef _WIN32
    if (runtime->unattended_host_ &&
        runtime->ForwardUserSessionData(remote_id, source_id, data, size, trusted)) return;
#endif
    if (!trusted) return;
  }
  // A service host must not expose its filesystem or clipboard.
  if (runtime->unattended_host_ &&
      (source_id == runtime->file_label_ ||
       source_id == runtime->file_feedback_label_ ||
       source_id == runtime->clipboard_label_ ||
       source_id == kClipboardFilesStream ||
       source_id == web_clipboard::kStream))
    return;
  // MiniRTC reports the browser's reliable control channel as data-stream.
  if ((source_id == runtime->control_data_label_ || source_id == kWebControlStream) &&
      runtime->transfers_.HandleBrowser(data, size, handler, remote_id)) return;
  if (source_id == web_clipboard::kStream) {
    runtime->clipboard_.ReceiveWeb(
        data, size, remote_id, handler);
    return;
  }
  if (source_id == kClipboardFilesStream) {
    runtime->clipboard_.ReceiveFiles(data, size, remote_id, handler);
    return;
  }
  if (source_id == runtime->file_label_) {
    runtime->transfers_.Receive(data, size, handler, remote_id);
    return;
  } else if (source_id == runtime->clipboard_label_) {
    runtime->clipboard_.ReceiveNativeText(data, size, remote_id, *handler, viewer);
    return;
  } else if (source_id == runtime->file_feedback_label_) {
    runtime->transfers_.HandleAck(data, size, handler, remote_id);
    return;
  }

  const std::string wire_id = handler->WireId(remote_id);
  MiniRtcPeerPtr* bound_peer =
      handler->BoundPeer(runtime->peer_);
  std::string json_str(data, size);
  if (viewer && source_id == viewer->control_data_label_ &&
      json_str.find("\"automation_result\"") != std::string::npos) {
    const auto reply = nlohmann::json::parse(json_str, nullptr, false);
    if (reply.is_object() && reply.value("type", nlohmann::json{}) == "automation_result") {
      const auto id = reply.find("id");
      if (reply.value("version", nlohmann::json{}) == 1 && id != reply.end() &&
          id->is_number_unsigned() && id->get<uint64_t>() <= INT64_MAX) {
        const auto result = reply.find("result");
        const bool applied = reply.value("ok", nlohmann::json{}) == true && result != reply.end() &&
            result->is_object() && result->value("state", nlohmann::json{}) == "applied";
        viewer->legacy_display_input_.Acknowledge(id->get<int64_t>(), applied);
      }
      return;
    }
  }
  if (json_str.find("\"automation\"") != std::string::npos) {
    const auto request = nlohmann::json::parse(json_str, nullptr, false);
    if (request.is_object() && request.value("type", nlohmann::json{}) == "automation") {
#if defined(__linux__) && !defined(__OHOS__)
      if (runtime->greeter_) return;
#endif
      if (source_id == runtime->control_data_label_ && runtime->IsAuthorizedController(remote_id))
        runtime->HandleAutomation(remote_id, request);
      return;
    }
  }
  const auto preview_json =
      json_str.find("\"deskhub_preview") != std::string::npos
          ? nlohmann::json::parse(json_str, nullptr, false)
          : nlohmann::json{};
  if (preview_json.is_object() &&
      preview_json.value("type", nlohmann::json{}) == "deskhub_preview") {
    if (source_id != runtime->control_data_label_ ||
        !runtime->IsAuthorizedController(remote_id))
      return;
    const auto subscription = PreviewSubscription::Parse(preview_json);
    if (!subscription) return;
    if (runtime->UsesHostMirror(remote_id)) {
      runtime->preview_subscriptions_.Set(remote_id, *subscription);
      if (subscription->audio) runtime->devices_.StartSpeakerCapturer();
      return;  // The persistent host has already applied/acknowledged this.
    }
    const auto previous = runtime->preview_subscriptions_.Get(remote_id);
    bool accepted = subscription->frame_rate <= 60 || ScreenCapturer::kSupportsHighFrameRate;
    // Apply encoder quality to this controller only; other controllers retain
    // their own demand. MiniRTC owns per-peer video/audio pause state.
    if (accepted && (!previous || subscription->IsNewerThan(*previous))) {
      if (subscription->fps > 0)
        accepted = MiniRtcUpdateVideoSettings(
                       bound_peer, wire_id.data(), wire_id.size(),
                       static_cast<MiniRtcVideoQuality>(subscription->quality),
                       subscription->fps == 15 ? 15 : subscription->frame_rate,
                       static_cast<MiniRtcVideoDegradationPreference>(
                           subscription->EncoderPreference())) == 0;
      if (accepted && (!previous || previous->max_bitrate_bps.value_or(0) !=
                                       subscription->max_bitrate_bps.value_or(0)))
        accepted = MiniRtcUpdateVideoBitrateLimit(
                       bound_peer, wire_id.data(), wire_id.size(),
                       subscription->max_bitrate_bps.value_or(0)) == 0;
      // Rebalancing bandwidth alone must not force every device to send a
      // keyframe. The pause API requests its own keyframes on resume.
      if (accepted && (!previous || previous->width != subscription->width ||
                       previous->height != subscription->height))
        accepted = MiniRtcUpdateVideoResolution(bound_peer, wire_id.data(),
                                         wire_id.size(), subscription->width,
                                         subscription->height) == 0;
      if (accepted)
        accepted =
            MiniRtcSetVideoSendPaused(bound_peer, wire_id.data(), wire_id.size(),
                               subscription->fps == 0) == 0;
      if (accepted)
        accepted =
            MiniRtcSetAudioSendPaused(bound_peer, wire_id.data(), wire_id.size(),
                               !subscription->audio) == 0;
      if (accepted && subscription->audio)
        runtime->devices_.StartSpeakerCapturer();
    }
    if (accepted) runtime->preview_subscriptions_.Set(remote_id, *subscription);
    const auto reply = nlohmann::json{
        {"type", "deskhub_preview_status"},
        {"version", subscription->version},
        {"request_id", subscription->request_id},
        {"accepted",
         accepted}}.dump();
    PeerSendReliableDataFrameToPeer(bound_peer, reply.data(), reply.size(),
                                runtime->control_data_label_.c_str(),
                                wire_id.data(), wire_id.size());
    return;
  }
  if (preview_json.is_object() &&
      preview_json.value("type", nlohmann::json{}) ==
          "deskhub_preview_status") {
    if (auto props = runtime->FindRemoteSession(remote_id);
        props && source_id == props->control_data_label_) {
      try {
        if ((preview_json.at("version") == 1 ||
             preview_json.at("version") == 2) &&
            preview_json.at("request_id").is_number_unsigned() &&
            preview_json.at("request_id").get<uint64_t>() > 0 &&
            preview_json.at("request_id").get<uint64_t>() <= UINT32_MAX &&
            preview_json.at("accepted").is_boolean()) {
          std::lock_guard lock(props->video_settings_mutex_);
          if (props->preview_subscription_supported_)
            props->confirmed_frame_rate_.PreviewReply(
                preview_json.at("request_id").get<uint32_t>(),
                preview_json.at("accepted").get<bool>());
        }
      } catch (...) {
      }
    }
    return;
  }
  RemoteAction remote_action{};
  if (!remote_action.from_json(json_str)) {
    if (remote_action.type == ControlType::cursor_image)
      LOG_WARN("Invalid cursor image packet");
    else
      LOG_ERROR("Failed to parse RemoteAction JSON payload");
    return;
  }
#if defined(__linux__) && !defined(__OHOS__)
  if (runtime->greeter_) {
    switch (remote_action.type) {
      case ControlType::host_infomation:
      case ControlType::video_settings:
      case ControlType::mouse:
      case ControlType::keyboard:
      case ControlType::keyboard_state:
      case ControlType::text_input:
      case ControlType::display_id:
      case ControlType::disconnect_lock_request:
        break;
      default:
        return;
    }
  }
#endif

  if (remote_action.type == ControlType::disconnect_lock_request) {
    if (!viewer && source_id == runtime->control_data_label_)
      runtime->QueueDisconnectLock(remote_id, handler, remote_action.lock_request_id);
    return;
  }
  if (remote_action.type == ControlType::disconnect_lock_result) {
    if (viewer && source_id == viewer->control_data_label_) {
      std::lock_guard lock(viewer->remote_version_mutex_);
      viewer->disconnect_lock_request_.Complete(remote_action.lock_request_id, remote_action.lock_accepted);
    }
    return;
  }

  if (remote_action.type == ControlType::create_virtual_display) {
    if (!viewer && source_id == runtime->control_data_label_)
      runtime->QueueVirtualDisplay(remote_id, handler, remote_action.virtual_display_request);
    return;
  }
  if (remote_action.type == ControlType::virtual_display_result) {
    if (viewer && source_id == viewer->control_data_label_ && !viewer->closing_ &&
        viewer->connection_status_ == MiniRtcConnectionConnected) {
      std::lock_guard lock(viewer->remote_version_mutex_);
      auto& request = viewer->virtual_display_;
      if (request.id == remote_action.virtual_display_request && !request.result)
        request.result = remote_action.virtual_display_slot;
    }
    return;
  }
#ifdef __APPLE__
  // Window subscriptions travel independently of the ordered button stream.
  // Keep a desktop release on the input worker, after its down and Escape,
  // even if the destination has already been unsubscribed here.
  const bool ordered_release = remote_action.type == ControlType::mouse &&
      IsMouseButtonUp(remote_action.m.flag) && remote_action.mouse_display >= 0 &&
      remote_action.pointer_sequence && source_id == runtime->keyboard_label_;
  if (!viewer && (remote_action.type == ControlType::display_windows ||
      remote_action.type == ControlType::display_resolution ||
      remote_action.type == ControlType::mouse || remote_action.type == ControlType::touch_frame) &&
      !runtime->CheckDisplayAction(remote_id, remote_action)) {
    if (remote_action.type == ControlType::display_windows) {
      std::unique_lock lock(runtime->connection_status_mutex_);
      auto sub = runtime->controller_displays_.find(remote_id);
      if (sub != runtime->controller_displays_.end()) sub->second.publish_view = true;
    }
    if (!ordered_release) return;
    // A resubscription before the worker runs must not revive this position.
    remote_action.binding = 0;
  }
#endif
  if (remote_action.type == ControlType::display_windows) {
    if (viewer || source_id != runtime->control_data_label_ ||
        !runtime->IsAuthorizedController(remote_id) ||
        !runtime->devices_.SupportsDisplayWindows()) return;
    std::unique_lock lock(runtime->connection_status_mutex_);
    auto it = runtime->controller_displays_.find(remote_id);
    if (it == runtime->controller_displays_.end()) return;
    it->second.windows = std::move(remote_action.window_displays);
#ifdef _WIN32
    it->second.separate_window_cursor = it->second.separate_main_cursor;
#else
    it->second.separate_window_cursor = remote_action.separate_display_cursor;
#endif
    return;
  }
  if (remote_action.type == ControlType::microphone_request) {
    if (!viewer && source_id == runtime->control_data_label_)
      runtime->HandleMicrophoneRequest(remote_id, handler, remote_action.microphone);
    return;
  }
  if (remote_action.type == ControlType::microphone_status) {
    if (viewer && source_id == viewer->control_data_label_) {
      std::lock_guard lock(viewer->microphone_reply_mutex_);
      if (viewer->microphone_request_id_ == remote_action.microphone.request_id)
        viewer->microphone_reply_ = remote_action.microphone.state;
    }
    return;
  }

  const auto save_resolution = [&](gui_detail::RemoteSession& session,
                                   const DisplayResolutionInfo& display) {
    const bool saved = runtime->remote_display_settings_.RememberResolution(
        session.device_preference_key_, display.CurrentPreference());
    session.display_resolution_.StateFor(display).SetPreference(false, saved);
    if (!saved) LOG_WARN("Could not save remote display resolution");
  };
  if (remote_action.type == ControlType::display_resolution_status) {
    if (auto props = runtime->FindRemoteSession(remote_id);
        props && source_id == props->control_data_label_ && !props->closing_ &&
        props->connection_status_ == MiniRtcConnectionConnected) {
      std::lock_guard lock(props->display_resolution_mutex_);
      auto& state = props->display_resolution_;
      const auto& change = remote_action.resolution_change;
      auto* display = state.RequestedDisplay(change);
      if (!display) {
        LOG_WARN("Display resolution: ignoring stale reply request={} slot={}",
                 change.request_id, change.display_id);
        return;
      }
      const auto confirmed = state.Complete(change, remote_action.display_resolutions, SDL_GetTicks());
      const auto* actual = FindResolutionDisplay(remote_action.display_resolutions, change);
      if (change.scale_percent && actual && !display->failed && !display->restoring_scale) {
        display->scale_save_failed = !runtime->remote_display_settings_.RememberScale(
            props->device_preference_key_, *actual);
        if (display->scale_save_failed) LOG_WARN("Could not save remote display scale");
      }
      LOG_INFO("Display resolution: reply request={} slot={} requested={}x{} accepted={} "
               "present={} current={}x{} pending={}", change.request_id, change.display_id,
               change.resolution.width, change.resolution.height, change.accepted, actual != nullptr,
               actual ? actual->current.width : 0, actual ? actual->current.height : 0, display->pending);
      if (confirmed) save_resolution(*props, *confirmed);
    }
    return;
  }
  if (remote_action.type == ControlType::display_resolution) {
    if (source_id == runtime->control_data_label_ || source_id == kWebControlStream)
      runtime->QueueDisplayResolutionChange(remote_id, handler, remote_action.resolution_change);
    return;
  }
  if (remote_action.type == ControlType::video_codec_status) {
    if (auto props = runtime->FindRemoteSession(remote_id);
        props && source_id == props->control_data_label_ &&
        !props->closing_ &&
        props->connection_status_ == MiniRtcConnectionConnected) {
      props->net_traffic_stats_.StoreRemoteVideoStatus(remote_action.vcs);
    }
    return;
  }

  if (remote_action.type == ControlType::video_settings_status) {
    if (auto props = runtime->FindRemoteSession(remote_id)) {
      if (source_id != props->control_data_label_) return;
      std::lock_guard lock(props->video_settings_mutex_);
      if (!props->video_settings_supported_ ||
          (remote_action.vs.frame_rate > 60 && !props->high_frame_rate_supported_)) return;
      const auto id = remote_action.vs.request_id;
      if (static_cast<int32_t>(id - props->initial_video_settings_request_) < 0 ||
          static_cast<int32_t>(id - props->video_settings_.request_id) > 0) return;
      if (remote_action.vs.accepted &&
          (!props->applied_video_settings_.accepted ||
           static_cast<int32_t>(remote_action.vs.request_id -
                                props->applied_video_settings_.request_id) > 0)) {
        props->applied_video_settings_ = remote_action.vs;
        props->confirmed_frame_rate_.SetEncoderRate(remote_action.vs.frame_rate);
        if (id != props->initial_video_settings_request_) {
          props->video_settings_save_failed_ =
              !runtime->remote_display_settings_.RememberVideoSettings(
                  props->device_preference_key_, remote_action.vs);
          if (props->video_settings_save_failed_)
            LOG_WARN("Could not save remote video settings");
        }
      }
      if (remote_action.vs.request_id != props->video_settings_.request_id) return;
      props->video_settings_pending_ = false;
      props->video_settings_failed_ = !remote_action.vs.accepted;
      if (remote_action.vs.accepted) {
        props->video_settings_ = remote_action.vs;
        props->applied_video_settings_ = remote_action.vs;
      } else {
        const auto request_id = props->video_settings_.request_id;
        props->video_settings_ = props->applied_video_settings_;
        props->video_settings_.request_id = request_id;
      }
    }
    return;
  }
  if (remote_action.type == ControlType::video_settings) {
    // Web multiplexes its reliable control actions on a single DataChannel.
    // Accept that transport's source alias while retaining controller admission.
    if ((source_id != runtime->control_data_label_ &&
         source_id != kWebControlStream) ||
        !runtime->IsAuthorizedController(remote_id))
      return;
    const auto& settings = remote_action.vs;
    const auto preview = runtime->preview_subscriptions_.Get(remote_id);
    remote_action.vs.accepted =
        (settings.frame_rate <= 60 || ScreenCapturer::kSupportsHighFrameRate) &&
        MiniRtcUpdateVideoSettings(
            bound_peer, wire_id.data(), wire_id.size(),
            static_cast<MiniRtcVideoQuality>(settings.quality),
            preview && preview->fps == 15 ? 15 : settings.frame_rate,
            static_cast<MiniRtcVideoDegradationPreference>(settings.preference)) == 0;
    if (remote_action.vs.accepted) {
      runtime->preview_subscriptions_.SetVideoFrameRate(remote_id, settings.frame_rate);
      runtime->preview_subscriptions_.SetConstantFrameRate(
          remote_id,
          settings.preference == MiniRtcVideoDegradationPreferenceDisabled);
    }
    LOG_INFO(
        "Video settings: source={} request={} quality={} fps={} preference={} "
        "accepted={}",
        source_id, settings.request_id, settings.quality, settings.frame_rate,
        settings.preference, remote_action.vs.accepted);
    remote_action.type = ControlType::video_settings_status;
    const auto message = remote_action.to_json();
    PeerSendReliableDataFrameToPeer(bound_peer, message.data(), message.size(),
                                runtime->control_data_label_.c_str(),
                                wire_id.data(), wire_id.size());
    return;
  }
  if (remote_action.type == ControlType::privacy_status) {
    const auto& props = viewer;
    if (!props || source_id != props->control_data_label_) return;
    std::optional<bool> confirmed;
    {
      std::lock_guard lock(props->privacy_status_mutex_);
      if (!props->privacy_status_received_ ||
          static_cast<int32_t>(remote_action.ps.revision - props->privacy_status_.revision) >= 0) {
        if (props->privacy_status_received_ &&
            static_cast<int32_t>(remote_action.ps.local_unlock_revision -
                                 props->privacy_status_.local_unlock_revision) > 0)
          props->privacy_unlock_notice_ = true;
        if (remote_action.ps.state == PrivacyState::on)
          props->privacy_unlock_notice_ = false;
        props->privacy_status_ = remote_action.ps;
        props->privacy_status_received_ = true;
        props->privacy_status_tick_ = SDL_GetTicks();
        if (props->privacy_unlock_notice_ || remote_action.ps.state == PrivacyState::on ||
            remote_action.ps.state == PrivacyState::starting)
          props->privacy_restore_pending_ = false;
        confirmed = props->privacy_request_.Confirm(remote_action.ps, props->privacy_status_tick_);
      }
    }
    if (confirmed && !props->closing_ && props->connection_status_ == MiniRtcConnectionConnected)
      runtime->SaveToolbarPreference(*props, &ToolbarPreferences::privacy_screen, *confirmed);
    return;
  }
  if (remote_action.type == ControlType::privacy_command) {
    if (runtime->unattended_host_) return;
    if (source_id == runtime->control_data_label_)
      runtime->QueuePrivacyCommand(remote_id, remote_action.pc);
    return;
  }
  if (RemoteInputDispatcher::Accepts(remote_action)) {
#if defined(__linux__) && !defined(__OHOS__)
    if (runtime->greeter_ && !runtime->greeter_->Active()) return;
#endif
    if (!runtime->IsAuthorizedController(remote_id)) return;
    if (remote_action.type == ControlType::touch_frame && source_id != runtime->mouse_label_) return;
    if (remote_action.type == ControlType::text_input &&
        source_id != runtime->keyboard_label_) return;
    RemoteInputDispatcher::Completion completion;
#ifdef __APPLE__
    if (remote_action.type == ControlType::display_id && remote_action.selection_request) {
      std::shared_lock lock(runtime->connection_status_mutex_);
      const auto epoch = runtime->controller_connection_epochs_.find(remote_id);
      if (epoch == runtime->controller_connection_epochs_.end()) return;
      completion = [runtime, remote_id, connection = epoch->second,
                    request = remote_action.selection_request](InputOutcome outcome) {
        if (outcome != InputOutcome::applied)
          runtime->RejectDisplaySelection(remote_id, connection, request);
      };
    }
#endif
    const auto result = runtime->remote_input_.Push(remote_id, remote_action, completion);
    if (completion && result != RemoteInputDispatcher::Result::queued)
      completion(InputOutcome::failed);
    if (result == RemoteInputDispatcher::Result::overflow)
      LOG_WARN(
          "Remote input queue overflow: clearing stale input and releasing "
          "keys/buttons");
    return;
  }
  if (remote_action.type == ControlType::audio_capture) {
    if (!runtime->IsAuthorizedController(remote_id)) return;
#ifdef _WIN32
    if (runtime->privacy_.Engaged() && !IsWindowsPrivacyDesktopAvailable())
      runtime->privacy_.SuspendForDesktop();
#endif
  }
  if (remote_action.type == ControlType::service_status) {
    if (auto props = runtime->FindRemoteSession(remote_id)) {
      runtime->ApplyRemoteServiceStatus(*props, remote_action.ss);
    }
    return;
  }

  if (remote_action.type == ControlType::cursor_image) {
    if (!viewer || (source_id != viewer->mouse_label_ &&
                    source_id != kCursorImageStream)) return;
    std::function<void()> refresh;
    {
      std::lock_guard lock(viewer->remote_cursor_state_mutex_);
      const auto id = remote_action.cursor_bitmap.image_id;
      // Repeated references do not change admission order. The sender has no
      // image-cache acknowledgement, so keeping both caches FIFO prevents
      // their eviction order from diverging.
      if (viewer->cursor_images_.Find(id)) return;
      auto bitmap = DecodeCursorImage(remote_action.cursor_bitmap);
      if (!bitmap) LOG_WARN("Failed to decode cursor image: id={}", id);
      if (bitmap && viewer->remote_cursor_state_.image_id == id)
        refresh = viewer->refresh_cursor_image_;
      // Keep failed entries in wire LRU order. A later state referencing one
      // can still display the semantic cursor.
      viewer->cursor_images_.Insert(id, std::move(bitmap));
    }
    if (refresh) refresh();
    return;
  }

  if (remote_action.type == ControlType::cursor_state) {
    const auto& props = viewer;
    if (!props || source_id != props->mouse_label_) return;

    std::lock_guard lock(props->remote_cursor_state_mutex_);
    const uint32_t previous_seq = props->remote_cursor_state_.seq;
    const bool is_newer =
        !props->remote_cursor_state_received_ ||
        static_cast<int32_t>(remote_action.cs.seq - previous_seq) > 0;
    if (is_newer) {
      const bool changed =
          !props->remote_cursor_state_received_ ||
          props->remote_cursor_state_.visible != remote_action.cs.visible ||
          props->remote_cursor_state_.shape != remote_action.cs.shape ||
          props->remote_cursor_state_.render_mode !=
              remote_action.cs.render_mode ||
          props->remote_cursor_state_.hidden_reason !=
              remote_action.cs.hidden_reason;
      CursorState merged = remote_action.cs;
      if (!remote_action.cs.position_update &&
          props->remote_cursor_state_received_) {
        merged.position_valid = props->remote_cursor_state_.position_valid;
        merged.x = props->remote_cursor_state_.x;
        merged.y = props->remote_cursor_state_.y;
        merged.display_id = props->remote_cursor_state_.display_id;
      }
      props->remote_cursor_state_ = merged;
      props->remote_cursor_state_received_ = true;
      props->cursor_presentation_.Observe(merged, SDL_GetTicks());
      if (changed) {
        LOG_DEBUG("Received cursor state: seq={}, visible={}, shape={}, "
                 "mode={}, reason={}",
                 remote_action.cs.seq, remote_action.cs.visible,
                 static_cast<int>(remote_action.cs.shape),
                 static_cast<int>(remote_action.cs.render_mode),
                 static_cast<int>(remote_action.cs.hidden_reason));
      }
    }
    return;
  }

  if (remote_action.type == ControlType::host_infomation) {
    if (source_id == runtime->control_data_label_ || source_id == kWebControlStream) {
      if (files_only) {
        runtime->transfers_.SetBrowserSupport(handler, remote_id,
            remote_action.i.supports_file_browser, remote_action.i.platform, false);
        const std::string name(remote_action.i.host_name, remote_action.i.host_name_size);
        if (viewer) {
          std::lock_guard lock(viewer->remote_version_mutex_);
          viewer->remote_host_name_ = name;
          viewer->recent_platform_ = remote_action.i.platform;
          viewer->remote_host_info_received_ = true;
          viewer->recent_connection_dirty_ = true;
        } else {
          std::unique_lock lock(runtime->connection_status_mutex_);
          auto& host = runtime->controller_hosts_[remote_id];
          host.name = name;
          host.platform = remote_action.i.platform;
          if (handler->incoming_history_) {
            auto& history = runtime->controller_history_[remote_id];
            history.record.remote_host_name = name;
            history.record.platform = host.platform;
            if (history.store) runtime->QueueIncomingHistory(history);
          }
          runtime->incoming_controllers_changed_ = true;
        }
        FreeRemoteAction(remote_action);
        return;
      }
      // Mobile panels send explicit requests, never a queued desktop copy.
      // HarmonyOS desktop advertises chunked text, unlike the mobile app.
      const auto& info = remote_action.i;
      const bool manual = info.platform == HostPlatform::IOS || info.platform == HostPlatform::Android ||
          (info.platform == HostPlatform::HarmonyOS && !info.supports_chunked_clipboard_text);
      handler->ClipboardText().SetSupport(remote_id, info.supports_chunked_clipboard_text,
                                          info.supports_clipboard_write_ack, manual);
      runtime->transfers_.SetBrowserSupport(handler, remote_id,
          remote_action.i.supports_file_browser, remote_action.i.platform, remote_action.i.supports_file_drag_out);
      runtime->clipboard_.SetFileSupport(remote_id, handler,
          remote_action.i.supports_file_clipboard && remote_action.i.file_clipboard_version == 2,
          info.supports_clipboard_folders,
          info.supports_clipboard_images && info.supports_clipboard_write_ack,
          info.supports_file_paste_request && info.supports_clipboard_write_ack);
    }
    bool is_client_mode = false;
    std::shared_ptr<GuiRuntime::RemoteSession> props;
    {
      std::shared_lock lock(runtime->remote_sessions_mutex_);
      auto props_it = runtime->remote_sessions_.find(remote_id);
      if (props_it != runtime->remote_sessions_.end()) {
        is_client_mode = true;
        props = props_it->second;
      }
    }

    if (is_client_mode) {
      if (props && source_id == props->control_data_label_) {
        if (!props->displays_.Update(remote_action)) {
          FreeRemoteAction(remote_action);
          return;
        }
        if (json_str.find("\"wake_on_lan\"") != std::string::npos) {
          const auto message = nlohmann::json::parse(json_str, nullptr, false);
          const auto info = message.find("host_info");
          if (info != message.end() && info->contains("wake_on_lan"))
            runtime->wake_.Learn(runtime->config_center_->ActiveServer().Key(),
                                 props->DeviceRecordId(), info->at("wake_on_lan"));
        }
        std::lock_guard lock(props->display_resolution_mutex_);
        auto& state = props->display_resolution_;
        for (const auto* confirmed : state.UpdateDisplays(
                 std::move(remote_action.display_resolutions), SDL_GetTicks())) {
          LOG_INFO("Display resolution: confirmed by host information, current={}x{}",
                   confirmed->current.width, confirmed->current.height);
          save_resolution(*props, *confirmed);
        }
      }
      if (props && source_id == props->control_data_label_) {
        std::lock_guard lock(props->remote_version_mutex_);
        props->remote_host_info_received_ = true;
        props->lock_on_disconnect_ = remote_action.lock_on_disconnect;
        props->other_controllers_connected_ = remote_action.other_controllers_connected;
        props->fixed_display_ = remote_action.fixed_display;
        if (remote_action.display_revision && remote_action.view_epoch != props->display_view_) {
          const int active = remote_action.active_display.value_or(-1);
          if (props->display_view_ || active != props->selected_display_.load())
            props->capture_state_ = GuiRuntime::RemoteSession::CaptureState::ResetPending;
          props->display_view_ = remote_action.view_epoch;
          props->capture_display_ = active;
          props->capture_epoch_ = active >= 0 ? 1u : 0u;
        }
        if (const auto epoch = remote_action.capture_epoch) {
          // Ignore repeated policy announcements. A fast login can go
          // straight from greeter to desktop without the waiting message.
          if (epoch != props->capture_epoch_ && (props->capture_epoch_ || *epoch == 0))
            props->capture_state_ = GuiRuntime::RemoteSession::CaptureState::ResetPending;
          props->capture_epoch_ = epoch;
          props->capture_display_ = remote_action.active_display.value_or(-1);
        }
        props->wayland_share_ended_ = remote_action.i.wayland_share_ended;
        props->vdd_unavailable_ = remote_action.i.vdd_unavailable;
        props->display_windows_supported_ = remote_action.i.supports_display_windows;
        props->display_input_supported_ = remote_action.i.supports_display_input;
        props->separate_display_cursor_supported_ = remote_action.i.supports_separate_display_cursor;
        props->display_windows_reported_ = remote_action.i.display_windows_reported;
        props->virtual_display_.available = remote_action.i.can_create_virtual_display;
        props->relative_mouse_supported_ = remote_action.i.supports_relative_mouse;
        props->precise_wheel_supported_ = remote_action.i.supports_precise_wheel;
        props->side_buttons_supported_ = remote_action.i.supports_side_buttons;
        const auto platform = remote_action.i.platform;
        auto layout_mode = KeyboardLayoutMode::Physical;
        if (remote_action.i.supports_text_input) {
          layout_mode = KeyboardLayoutMode::PhysicalWithText;
          if (platform == HostPlatform::Linux) layout_mode = KeyboardLayoutMode::Text;
#if defined(__linux__) && !defined(__OHOS__)
          // Sending '?' as text bypasses the Windows IME. Forward Shift+/
          // so the host can choose between full-width and ASCII punctuation.
          if (platform == HostPlatform::Windows) layout_mode = KeyboardLayoutMode::Ime;
#endif
        }
#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
        if (platform == HostPlatform::MacOS) {
          // Older Macs can advertise text while an IME is already active.
          // Keep ordinary typing keys available to that IME until the host
          // explicitly identifies a plain keyboard layout.
          if (remote_action.prefers_ime_keys.value_or(false))
            layout_mode = KeyboardLayoutMode::Ime;
          else if (remote_action.i.supports_text_input)
            layout_mode = remote_action.prefers_ime_keys.has_value()
                              ? KeyboardLayoutMode::Text
                              : KeyboardLayoutMode::ImeFallback;
        }
#endif
        props->supports_text_input_ = remote_action.i.supports_text_input;
        props->keyboard_layout_mode_ = layout_mode;
        props->microphone_supported_ = remote_action.i.supports_microphone;
        if (props->remote_platform_ != platform) {
          props->remote_platform_ = platform;
          props->LoadKeyboardMapping(*runtime->config_center_);
        }
        props->recent_platform_ = remote_action.i.platform;
        props->remote_app_version_ = IsValidAppVersion(remote_action.i.app_version)
                                        ? remote_action.i.app_version : "";
      }
      // Negotiate live settings only on the reliable control stream. Old
      // hosts omit this capability and retain their existing video behavior.
      if (props && source_id == props->control_data_label_) {
        std::lock_guard lock(props->video_settings_mutex_);
        const bool restore_settings =
            remote_action.i.supports_video_settings && !props->video_settings_supported_;
        props->preview_subscription_supported_ =
            remote_action.i.supports_deskhub_preview;
        props->preview_resolution_supported_ =
            remote_action.i.supports_deskhub_resolution;
        props->high_frame_rate_supported_ = remote_action.i.supports_high_frame_rate;
        if (restore_settings) {
          const auto next_id = props->video_settings_.request_id + 1;
          const auto saved = runtime->remote_display_settings_.GetVideoSettings(
              props->device_preference_key_);
          props->video_settings_ = saved.value_or(GuiRuntime::RemoteSession::kDefaultVideoSettings);
          props->video_settings_.request_id = next_id;
          props->initial_video_settings_request_ = next_id;
          props->applied_video_settings_ = GuiRuntime::RemoteSession::kDefaultVideoSettings;
          props->video_settings_save_failed_ = false;
        }
        if (!props->high_frame_rate_supported_) {
          props->video_settings_.frame_rate = std::min(60, props->video_settings_.frame_rate);
          props->applied_video_settings_.frame_rate = std::min(60, props->applied_video_settings_.frame_rate);
        }
        props->preview_fps15_supported_ = remote_action.i.supports_deskhub_fps15;
        props->preview_bandwidth_supported_ = remote_action.i.supports_deskhub_bandwidth;
        props->video_settings_supported_ =
            remote_action.i.supports_video_settings;
        if (restore_settings) {
          RemoteAction settings{};
          settings.type = ControlType::video_settings;
          props->video_settings_pending_ = true;
          props->video_settings_request_tick_ = SDL_GetTicks();
          settings.vs = props->video_settings_;
          const auto message = settings.to_json();
          MiniRtcSendReliableDataFrame(
              handler->BoundPeer(props->peer_),
              message.data(), message.size(),
              props->control_data_label_.c_str());
        }
      }
      // client mode
      if (props) {
        std::lock_guard lock(props->remote_version_mutex_);
        if (props->remote_host_name_.empty()) {
          props->remote_host_name_ = std::string(remote_action.i.host_name,
                                                 remote_action.i.host_name_size);
          LOG_DEBUG("Remote hostname: [{}]", props->remote_host_name_);
        }
        // Preserve legacy hosts' initial display list on their original data
        // channel; live topology updates use the reliable control channel.
        if (source_id == props->control_data_label_ ||
            (source_id == props->data_label_ && !props->remote_host_info_received_ &&
             props->display_info_list_.empty())) {
          std::vector<DisplayInfo> displays;
          displays.reserve(remote_action.i.display_num);
          for (int i = 0; i < remote_action.i.display_num; i++) {
            displays.emplace_back(remote_action.i.display_list[i],
                                  remote_action.i.left[i], remote_action.i.top[i],
                                  remote_action.i.right[i], remote_action.i.bottom[i]);
          }
          props->display_windows_.SetDisplays(props->display_info_list_, displays);
          props->display_info_list_ = std::move(displays);
        }
        props->recent_connection_dirty_ = true;
      }
      FreeRemoteAction(remote_action);
    } else {
      // server mode
      std::string host_name(remote_action.i.host_name,
                            remote_action.i.host_name_size);
      {
        std::unique_lock lock(runtime->connection_status_mutex_);
        auto& host = runtime->controller_hosts_[remote_id];
        host.name = host_name;
#ifdef __APPLE__
        if ((source_id == runtime->control_data_label_ || source_id == kWebControlStream) &&
            remote_action.display_updates_version == 1 && !host.display_updates) {
          host.display_updates = true;
          runtime->live_displays_dirty_ = true;
        }
#endif
        if (source_id == runtime->control_data_label_)
          host.platform = remote_action.i.platform;
        if (handler->incoming_history_) {
          auto& history = runtime->controller_history_[remote_id];
          auto& record = history.record;
          if (record.remote_host_name != host_name || record.platform != remote_action.i.platform) {
            record.remote_host_name = host_name;
            record.platform = remote_action.i.platform;
            if (history.store) runtime->QueueIncomingHistory(history);
          }
        }
        runtime->incoming_controllers_changed_ = true;
        if (source_id == runtime->control_data_label_) {
          if (remote_action.i.supports_cursor_image)
            runtime->cursor_image_controllers_.insert(remote_id);
          else
            runtime->cursor_image_controllers_.erase(remote_id);
          if (remote_action.i.supports_video_codec_status)
            runtime->codec_status_controllers_.insert(remote_id);
          else
            runtime->codec_status_controllers_.erase(remote_id);
        }
      }
      LOG_DEBUG("Remote hostname: [{}]", host_name);
      if (source_id == runtime->control_data_label_) {
        // Admit automatic privacy before the same hello can release capture.
        runtime->SetControllerPrivacySupport(
            remote_id, remote_action.i.supports_privacy_screen);
        runtime->ReceiveDisplayResolutionStartup(remote_id, handler,
            std::move(remote_action.preferred_display_resolutions));
      }
      FreeRemoteAction(remote_action);
    }
  } else {
    if (remote_action.type == ControlType::audio_capture) {
      runtime->preview_subscriptions_.SetLegacyAudio(remote_id, remote_action.a);
      if (runtime->UsesHostMirror(remote_id)) {
        if (remote_action.a) runtime->devices_.StartSpeakerCapturer();
        return;
      }
      // A negotiated subscription remains authoritative if a legacy capture
      // command arrives after it (e.g. when unmuting an inactive window).
      const auto subscription = runtime->preview_subscriptions_.Get(remote_id);
      const bool paused = subscription ? !subscription->audio : !remote_action.a;
      const int ret = MiniRtcSetAudioSendPaused(bound_peer, wire_id.data(),
                                         wire_id.size(), paused);
      if (remote_action.a)
        runtime->devices_.StartSpeakerCapturer();
      else if (ret != 0 && !runtime->preview_subscriptions_.WantsAudio(runtime->ConnectedControllers()))
        // On legacy transports stop shared capture only after the last listener.
        runtime->devices_.StopSpeakerCapturer();
    }
  }
}

InputOutcome GuiRuntime::ApplyRemoteInput(const std::string& remote_id,
                                          const RemoteInputDispatcher::Input& remote_action) {
#if defined(__linux__) && !defined(__OHOS__)
  if (greeter_ && !greeter_->Active()) return InputOutcome::ignored;
#endif
  if (!IsAuthorizedController(remote_id)) return InputOutcome::ignored;
#if defined(__APPLE__) || defined(_WIN32)
  // Earlier viewers identified drag Escapes only by their display revision.
  // The host may already have cancelled this press during display removal.
  if (remote_action.type == ControlType::keyboard &&
      (remote_action.drag_escape || remote_action.display_revision) &&
      remote_action.k.key_value == 0x1b) {
    if (remote_action.k.flag == KeyFlag::key_up) return InputOutcome::ignored;
    return devices_.CancelRemoteDrag(remote_id) ? InputOutcome::applied : InputOutcome::failed;
  }
#endif
#ifdef __APPLE__
  if ((remote_action.type == ControlType::mouse || remote_action.type == ControlType::touch_frame) &&
      !CheckDisplayAction(remote_id, remote_action)) {
    // Never inject a position from a retired display. Release only this
    // controller's held button and let the dispatcher retry a failed up.
    if (remote_action.type == ControlType::mouse && IsMouseButtonUp(remote_action.m.flag) &&
        !devices_.ReleaseRemoteMouseButtons(remote_id, 1u << MouseButtonIndex(remote_action.m.flag),
                                             remote_action.mouse_display))
      return InputOutcome::failed;
    return InputOutcome::ignored;
  }
#endif
  if (ViewportPending() && (remote_action.type == ControlType::mouse ||
                            remote_action.type == ControlType::touch_frame))
    return InputOutcome::ignored;
  if (remote_action.type == ControlType::mouse && remote_action.m.relative &&
      !HostSupportsRelativeMouse())
    return InputOutcome::ignored;
  if (remote_action.type == ControlType::text_input) {
    return keyboard_.ApplyRemoteText(remote_id, remote_action.text);
  }
#ifdef _WIN32
  const bool keyboard_input = remote_action.type == ControlType::keyboard ||
                              remote_action.type == ControlType::keyboard_state;
  if (!keyboard_input && privacy_.Engaged() &&
      !IsWindowsPrivacyDesktopAvailable())
    privacy_.SuspendForDesktop();
#endif
  if (remote_action.type == ControlType::service_command) {
    if (privacy_.Engaged()) {
      privacy_.Fail(
          "Security shortcut requested; privacy screen will turn off");
    }
#if _WIN32
    if (remote_action.c.flag == ServiceCommandFlag::send_sas) {
      pending_windows_service_sas_.store(true, std::memory_order_relaxed);
      return InputOutcome::applied;
    } else if (remote_action.c.flag == ServiceCommandFlag::lock_workstation) {
      if (!LockWorkStation()) {
        LOG_WARN("Remote lock workstation request failed, error={}",
                 GetLastError());
        return InputOutcome::failed;
      }
      return InputOutcome::applied;
    }
#elif defined(__OHOS__)
    if (!SendHarmonySystemShortcut(remote_action.c.flag)) {
      LOG_WARN(
          "Harmony system shortcut unsupported or unauthorized, command={}",
          static_cast<int>(remote_action.c.flag));
      return InputOutcome::failed;
    }
    return InputOutcome::applied;
#endif
    return InputOutcome::ignored;
  }

  int display = remote_action.mouse_display;
  if (remote_action.type == ControlType::touch_frame ||
      (remote_action.type == ControlType::mouse && display < 0)) {
    std::shared_lock lock(connection_status_mutex_);
    const auto it = controller_displays_.find(remote_id);
    if (it == controller_displays_.end()) return InputOutcome::ignored;
    display = it->second.main_slot;
  }
  if (remote_action.type == ControlType::touch_frame)
    return devices_.ApplyTouch(remote_id, remote_action, display);
  if (is_server_mode_ && remote_action.type == ControlType::mouse) {
    std::lock_guard lock(remote_pointer_input_mutex_);
    const auto now = std::chrono::steady_clock::now();
    auto [position, first] = last_remote_pointer_input_time_.try_emplace(remote_id, now);
    // Relative input has no predicted screen position. Its sender needs the
    // host's actual hotspot to point at menus while its own mouse is captured.
    position->second = remote_action.m.relative ? std::chrono::steady_clock::time_point{} : now;
    if (first) LOG_INFO("Remote pointer input received");
  }

  if (remote_action.type == ControlType::mouse) {
    return devices_.ApplyRemoteMouse(remote_id, remote_action.m.flag, display,
        [this, &remote_id, &remote_action, display] {
          // Restore the endpoint only after checking button ownership. Keep
          // it and the release together, even if motion injection fails.
          if (remote_action.restore_position) {
            RemoteAction endpoint = remote_action;
            endpoint.m.flag = MouseFlag::move;
            endpoint.mouse_click_compatibility = false;
            endpoint.focus_request = 0;
            InjectRemoteMouse(remote_id, std::move(endpoint), display);
          }
          return InjectRemoteMouse(remote_id, remote_action, display);
        });
  } else if (remote_action.type == ControlType::keyboard) {
    return keyboard_.ApplyRemoteEvent(remote_id, remote_action);
  } else if (remote_action.type == ControlType::keyboard_state) {
    return keyboard_.ApplyRemoteState(remote_id, remote_action);
  } else if (remote_action.type == ControlType::display_id) {
#ifdef __APPLE__
    const bool valid = CheckDisplayAction(remote_id, remote_action);
    {
      std::unique_lock lock(connection_status_mutex_);
      auto it = controller_displays_.find(remote_id);
      if (it != controller_displays_.end() && it->second.view.revision) {
        if (it->second.StartSelection(remote_action, valid)) {
          waiting_for_display_frame_ = true;
          lock.unlock();
          keyboard_.ReleaseRemotePressedKeys(remote_id, "display_switch");
          devices_.ReleaseRemoteMouseButtons(remote_id);
          devices_.ReleaseTouch(remote_id);
        }
        return InputOutcome::applied;
      }
    }
    if (!valid) return InputOutcome::ignored;
#endif
    const int ret = devices_.SwitchDisplay(remote_id, remote_action.d);
    if (ret == 0) return InputOutcome::applied;
    LOG_WARN("Display switch failed, display_id={}", remote_action.d);
    return InputOutcome::failed;
  }
  return InputOutcome::ignored;
}

InputOutcome GuiRuntime::InjectRemoteMouse(const std::string& remote_id,
                                          RemoteAction remote_action, int display) {
#if _WIN32
  auto& mouse = remote_action.m;
  POINT anchor{};
  const HWND locked = mouse.relative ? nullptr : GetLockedMouseWindow(anchor);
  bool translated = false;
  if (locked) {
    const auto displays = devices_.display_info_list();
    if (display < 0 || display >= static_cast<int>(displays.size())) return InputOutcome::failed;
    const auto target = GetWindowsInputDisplayBounds(displays[display]);
    if (target && PtInRect(&*target, anchor)) {
      if (!std::isfinite(mouse.x) || !std::isfinite(mouse.y)) return InputOutcome::failed;
      mouse = locked_mouse_motion_[remote_id].Translate(mouse, locked, *target);
      translated = true;
    }
  }
  if (!translated) locked_mouse_motion_.erase(remote_id);
  if (is_server_mode_) {
    POINT target{};
    const auto map_position = [&] {
      return BuildAbsoluteMousePosition(devices_.display_info_list(), display,
                                        mouse.x, mouse.y, target);
    };
    // A first click may activate a higher-integrity window. Avoid hit testing and
    // copying the display list on the ordinary mouse-move path.
    const bool motion = mouse.flag == MouseFlag::move;
    const bool has_target = !motion &&
                            (mouse.relative ? GetPhysicalCursorPos(&target) != FALSE
                                            : map_position());
    std::string response;
    const bool delivered = DispatchDesktopInput(
        [&] {
          return SelectWindowsInputRoute(
              windows_consent_ui_.load(), local_service_available_.load(),
              motion ? WindowsInputKind::mouse_move
                     : WindowsInputKind::mouse_button_or_wheel,
              has_target ? &target : nullptr);
        },
        [&] {
          SetLastError(ERROR_SUCCESS);
          const bool sent = devices_.SendMouseCommand(remote_action, display);
          return LocalInputResult(sent, 1, GetLastError());
        },
        [&]() -> DesktopInputResult {
          int x = 0, y = 0;
          if (mouse.relative) {
            if (mouse.flag == MouseFlag::move) {
              if (!std::isfinite(mouse.dx) || !std::isfinite(mouse.dy)) return {};
              x = std::lround(std::clamp(mouse.dx, -kMaxRelativeMouseDelta,
                                         kMaxRelativeMouseDelta));
              y = std::lround(std::clamp(mouse.dy, -kMaxRelativeMouseDelta,
                                         kMaxRelativeMouseDelta));
            }
          } else {
            if (!has_target && !map_position()) {
              LOG_WARN(
                  "Secure desktop mouse injection skipped, invalid display "
                  "mapping: display_index={}, x={}, y={}",
                  display, remote_action.m.x, remote_action.m.y);
              return {};
            }
            x = target.x;
            y = target.y;
          }

          response = devices_.SendServiceMouseCommand(x, y, mouse);
          auto json = nlohmann::json::parse(response, nullptr, false);
          const bool sent = json.is_object() && json.value("ok", false);
          static thread_local bool logged_service_input = false;
          if (sent && !logged_service_input) {
            logged_service_input = true;
            LOG_INFO("Secure desktop pointer injection succeeded: stage='{}', desktop='{}'",
                     WindowsInputStage(), json.value("desktop", ""));
          }
          if (sent) return {true};
          const std::string error =
              json.is_object() ? json.value("error", "") : "";
          // An older service explicitly rejected the new command before injection.
          if (((mouse.relative && error == "unknown_command") ||
               (IsSideButton(mouse.flag) && error == "invalid_mouse_flag")) &&
              PreferUserDesktopInput(IsCurrentSessionUserDesktopActive(),
                                     windows_consent_ui_.load()))
            return {false, DesktopInputRetry::local};
          return DesktopInputResult::ServiceFailure(error);
        });
    if (!delivered && !response.empty() && ShouldLogWindowsInputFailure()) {
      LOG_WARN(
          "Windows service mouse injection failed, stage={}, flag={}, response={}",
          WindowsInputStage(),
          static_cast<int>(remote_action.m.flag), response);
    }
    return delivered ? InputOutcome::applied : InputOutcome::failed;
  }
#endif
  uint64_t modifier_flags = 0;
#ifdef __APPLE__
  modifier_flags = keyboard_.RemotePointerModifierFlags(remote_id);
#endif
  return devices_.SendMouseCommand(remote_action, display, modifier_flags)
      ? InputOutcome::applied : InputOutcome::failed;
}

}  // namespace crossdesk
