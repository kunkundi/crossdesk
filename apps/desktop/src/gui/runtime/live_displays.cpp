#ifdef __APPLE__
#include "runtime/gui_runtime.h"
#include "rd_log.h"
#include "platform/macos/screen_capturer/screen_capturer_sck.h"

#include <display_stream_id.h>
#include <remote_action_json.h>
#include <nlohmann/json.hpp>

namespace crossdesk {
using gui_detail::ConnectionState;
using gui_detail::DisplayClock;
using gui_detail::VideoNegotiationState;
using gui_detail::VideoStreams;

namespace {

// Preserve indices, including holes. Legacy controllers can only receive
// streams registered at connection time and the reserved extended desktop.
std::vector<DisplayInfo> VisibleOutputs(std::vector<DisplayInfo> outputs, size_t baseline,
                                        const VideoNegotiationState* video) {
  if (!video && outputs.size() > baseline) {
    const bool extended = outputs[baseline].stream.stream_id == MakeDisplayStreamId(baseline);
    outputs.resize(baseline + extended);
  }
  for (size_t i = 0; i < outputs.size(); ++i) {
    auto& output = outputs[i];
    if (i == baseline) output.name = kCrossDeskVirtualDisplayName;
    const auto& id = output.stream.stream_id;
    if (!output.handle || output.width <= 0 || output.height <= 0 || id.empty() ||
        (video ? !video->outgoing.contains(id) : id != MakeDisplayStreamId(i)))
      output = {};
  }
  if (video) {
    while (outputs.size() > 1 && !outputs.back().stream.binding) outputs.pop_back();
    if (outputs.empty()) outputs.emplace_back();
  }
  return outputs;
}

}  // namespace

void VideoNegotiationState::Observe(const MiniRtcRenegotiationEvent& event) {
  const bool ready = event.status == MiniRtcRenegotiationReady;
  if (ready || event.status == MiniRtcRenegotiationClosed) *this = {};
  if (event.status == MiniRtcRenegotiationClosed) return;
  supported = event.supported;
  pending = false;
  outgoing.clear();
  for (size_t i = 0; i < event.stream_count; ++i) outgoing.insert(event.stream_ids[i]);
  if (ready) configured = outgoing;
  // Keep the confirmed streams after a refusal or a partial answer. Wait for
  // the target to change before proposing the same additions again.
  if (ready || (event.status == MiniRtcRenegotiationApplied && outgoing == configured)) {
    failure.reset();
    return;
  }
  Failed(configured);
  LOG_WARN("Video update incomplete: requested={}, active={}", configured.size(), outgoing.size());
}

void VideoNegotiationState::Failed(const VideoStreams& target) {
  if (!failure) {
    failure.emplace();
    failure->target = target;
    // If a replacement failed, try removing obsolete channels on their own.
    VideoStreams keep;
    for (const auto& id : target)
      if (outgoing.contains(id)) keep.insert(id);
    if (keep.size() < target.size() && keep.size() < outgoing.size())
      failure->cleanup = std::move(keep);
  } else {
    // Cleanup also failed. Block only the original target, not future topologies.
    failure->cleanup.reset();
  }
  failure->retry_at = DisplayClock::time_point::max();
}

DisplayClock::time_point VideoNegotiationState::NextUpdateAt(const VideoStreams& desired) const {
  using Time = DisplayClock::time_point;
  if (pending) return Time::max();
  if (failure && failure->target == desired)
    return failure->cleanup ? Time::min() : failure->retry_at;
  return configured == desired && outgoing == desired ? Time::max() : Time::min();
}

void VideoNegotiationState::Apply(MiniRtcPeerPtr* peer, const std::string& remote_id,
                                  const VideoStreams& desired) {
  if (failure && (failure->target != desired || !failure->cleanup)) failure.reset();
  const auto& target = failure ? *failure->cleanup : desired;
  const auto failed = [&](int status) {
    Failed(desired);
    // A busy API has not accepted the request and will not send a callback.
    if (status == MiniRtcRenegotiationRetry)
      failure->retry_at = DisplayClock::now() + std::chrono::seconds(1);
  };
  // Each successful edit changes MiniRTC's desired list, even if a later
  // edit fails. Keep it separate from the last confirmed outgoing streams.
  for (auto it = configured.begin(); it != configured.end();) {
    if (target.contains(*it)) {
      ++it;
      continue;
    }
    if (int status =
            MiniRtcRemoveVideoStreamFromPeer(peer, remote_id.data(), remote_id.size(), it->c_str()))
      return failed(status);
    it = configured.erase(it);
  }
  for (const auto& name : target) {
    if (configured.contains(name)) continue;
    if (int status =
            MiniRtcAddVideoStreamToPeer(peer, remote_id.data(), remote_id.size(), name.c_str()))
      return failed(status);
    configured.insert(name);
  }
  const int result = MiniRtcRenegotiate(peer, remote_id.data(), remote_id.size());
  if (result < 0) return failed(result);
  pending = result == 0;
  if (!pending) failure.reset();
}

RemoteDisplayBinding SessionDeviceManager::CaptureBinding(int slot) const {
  std::lock_guard lock(display_info_mutex_);
  if (slot < 0 || size_t(slot) >= display_info_list_.size() || !display_info_list_[slot].handle)
    return {};
  return display_info_list_[slot].stream;
}

// Returns true when the main input target was removed. A retired detached
// window can also own a mouse gesture, but must not reset keyboard focus.
bool ConnectionState::ControllerDisplays::RefreshView(std::vector<DisplayInfo> outputs,
                                                      int extension, bool live,
                                                      std::vector<int>& retired) {
  const auto valid = [&](int slot) {
    return slot >= 0 && size_t(slot) < outputs.size() && outputs[slot].stream.binding;
  };
  const auto retained = [&](int slot) {
    return valid(slot) && (!view.revision || view.Matches(slot, outputs[slot].stream));
  };
  std::erase_if(windows, [&](int slot) {
    if (retained(slot)) return false;
    retired.push_back(slot);
    return true;
  });
  const bool removed = !retained(main_slot);
  const bool release = removed && main_slot >= 0;
  if (removed) {
    main_slot = -1;
    for (size_t i = 0; i < outputs.size(); ++i) {
      if (!valid(int(i)) || int(i) == extension) continue;
      if (main_slot < 0 || outputs[i].is_primary) main_slot = int(i);
    }
    if (main_slot < 0 && valid(extension)) main_slot = extension;
  }
  if (!live) return release;
  if (!view.epoch || release || (removed && main_slot >= 0)) ++view.epoch;
  if (view.outputs != outputs) {
    view.outputs = std::move(outputs);
    ++view.revision;
    publish_view = true;
  }
  if (selection.target >= 0 && !view.Valid(selection.target, selection.binding))
    FinishSelection(selection.request, false);
  return release;
}

void SessionDeviceManager::UpdateLiveDisplays(const std::vector<std::string>& controllers,
                                              bool force) {
  // Expire first-frame waits even if capture is paused.
  owner_.UpdateDisplaySelections();
  if (!screen_capturer_) return;
  const auto baseline = DisplayStreamCount();
  auto* capture = static_cast<ScreenCapturerSck*>(screen_capturer_);
  if (capture->RefreshActiveDisplays(baseline, !controllers.empty(), force)) {
    const size_t primary = owner_.selected_display_.load();
    std::string previous;
    {
      std::lock_guard lock(display_info_mutex_);
      if (primary < display_info_list_.size())
        previous = display_info_list_[primary].stream.stream_id;
    }
    const auto current = SyncDisplayInfo();
    if (primary < current.size() && !current[primary].stream.stream_id.empty() &&
        current[primary].stream.stream_id != previous) {
      std::lock_guard lock(display_captures_mutex_);
      SwitchPrimaryDisplay(int(primary));
    }
    owner_.live_displays_dirty_ = true;
    owner_.display_geometry_changed_ = true;
  }

  const auto now = DisplayClock::now();
  if (controllers.empty() ||
      (!owner_.live_displays_dirty_.exchange(false) && !force && now < next_live_update_))
    return;
  next_live_update_ = DisplayClock::time_point::max();
  const auto slots = display_info_list();
  // SCK suspends input while switching outputs. Don't revoke the controller's
  // subscription during that gap: PollMacFollow needs it to confirm the frame.
  // A retired output has no binding and still follows normal removal handling.
  const size_t primary = owner_.selected_display_.load();
  if (owner_.ViewportPending() && primary < slots.size() &&
      !slots[primary].handle && slots[primary].stream.binding) {
    owner_.live_displays_dirty_ = true;
    return;
  }
  VideoStreams desired;
  for (const auto& slot : slots)
    if (!slot.stream.stream_id.empty()) desired.insert(slot.stream.stream_id);
  // The temporary desktop's stream stays negotiated across its destruction.
  if (baseline && baseline < kMaxResolutionDisplays) desired.insert(MakeDisplayStreamId(baseline));

  std::vector<std::string> revoked;
  std::vector<std::pair<std::string, std::vector<int>>> retired_windows;
  std::vector<std::pair<std::string, uint64_t>> changes;
  {
    std::unique_lock lock(owner_.connection_status_mutex_);
    for (const auto& id : controllers) {
      auto sub = owner_.controller_displays_.find(id);
      if (sub == owner_.controller_displays_.end()) continue;
      auto& displays = sub->second;
      auto host = owner_.controller_hosts_.find(id);
      auto epoch = owner_.controller_connection_epochs_.find(id);
      VideoNegotiationState* video = nullptr;
      if (host != owner_.controller_hosts_.end() && host->second.display_updates &&
          host->second.video.supported && epoch != owner_.controller_connection_epochs_.end())
        video = &host->second.video;
      if (!video && displays.view.revision) continue;
      std::vector<int> retired;
      if (displays.RefreshView(VisibleOutputs(slots, baseline, video), int(baseline),
                               video != nullptr, retired))
        revoked.push_back(id);
      else if (!retired.empty())
        retired_windows.emplace_back(id, std::move(retired));
      // Keep the visible view current, but wait for login before submitting
      // the latest topology. Authenticated LAN sessions have their own socket.
      if (!video || (!owner_.signal_connected_ && !id.starts_with("lan/"))) continue;
      const auto due = video->NextUpdateAt(desired);
      if (due <= now)
        changes.emplace_back(id, epoch->second);
      else
        next_live_update_ = std::min(next_live_update_, due);
    }
  }
  // Clear buttons held on removed or rebound slots before publishing the
  // replacement bindings. Preserve other presses on the same connection.
  for (const auto& [id, retired] : retired_windows) {
    remote_mouse_buttons_.ReleaseController(id,
        [this](unsigned mask) { return ReleaseMouseButtonMask(mask); }, kAllMouseButtons, retired);
  }
  for (const auto& id : revoked) {
    owner_.keyboard_.ReleaseRemotePressedKeys(id, "display_removed");
    ReleaseRemoteMouseButtons(id);
    ReleaseTouch(id);
  }
  for (const auto& [id, epoch] : changes) {
    const int result =
        owner_.WithController(id, [&](MiniRtcPeerPtr* peer, const std::string& wire) {
          std::unique_lock lock(owner_.connection_status_mutex_);
          const auto current = owner_.controller_connection_epochs_.find(id);
          if (current == owner_.controller_connection_epochs_.end() || current->second != epoch)
            return 0;
          auto host = owner_.controller_hosts_.find(id);
          if (host == owner_.controller_hosts_.end() || !host->second.video.supported) return 0;
          auto& video = host->second.video;
          video.Apply(peer, wire, desired);
          next_live_update_ = std::min(next_live_update_, video.NextUpdateAt(desired));
          return 0;
        });
    if (result < 0) next_live_update_ = std::min(next_live_update_, now + std::chrono::seconds(1));
  }
}

bool ConnectionState::ControllerDisplays::StartSelection(const RemoteAction& action,
                                                         bool available) {
  if (action.selection_request <= selection.request) {
    publish_view = true;
    return false;
  }
  available = available && view.Valid(action.d, action.binding);
  if (!available || action.d == main_slot) {
    FinishSelection(action.selection_request, available);
    return false;
  }
  selection = {action.selection_request, action.d, action.binding,
               DisplayClock::now() + std::chrono::seconds(5)};
  return true;
}

// A queued request can be discarded before ApplyRemoteInput runs.
void ConnectionState::RejectDisplaySelection(const std::string& id, uint64_t connection,
                                             uint64_t request) {
  std::unique_lock lock(connection_status_mutex_);
  const auto epoch = controller_connection_epochs_.find(id);
  if (epoch == controller_connection_epochs_.end() || epoch->second != connection) return;
  const auto sub = controller_displays_.find(id);
  if (sub != controller_displays_.end() && request > sub->second.selection.request)
    sub->second.FinishSelection(request, false);
}

// Keep the old source subscribed until a frame arrives or the request expires.
void ConnectionState::UpdateDisplaySelections(int slot, const std::string& stream) {
  if (!waiting_for_display_frame_) return;
  std::unique_lock lock(connection_status_mutex_);
  const auto now = DisplayClock::now();
  bool waiting = false;
  for (auto& [id, sub] : controller_displays_) {
    const auto& request = sub.selection;
    if (request.target < 0) continue;
    if (now >= request.deadline) {
      sub.FinishSelection(request.request, false);
    } else if (request.target == slot && sub.view.Valid(slot, request.binding) &&
               sub.view.outputs[slot].stream.stream_id == stream) {
      if (sub.main_slot != slot) ++sub.view.epoch;
      sub.main_slot = slot;
      sub.FinishSelection(request.request, true);
    } else {
      waiting = true;
    }
  }
  waiting_for_display_frame_ = waiting;
}

void GuiRuntime::ProjectDisplayInformation(const std::string& id, nlohmann::json& host) {
  if (!host.contains("displays")) return;
  gui_detail::DisplayView view;
  gui_detail::DisplaySelection selection;
  int active = -1;
  {
    std::unique_lock lock(connection_status_mutex_);
    if (auto it = controller_displays_.find(id); it != controller_displays_.end()) {
      // Consume only the snapshot we send. Changes during the send stay pending.
      it->second.publish_view = false;
      view = it->second.view;
      selection = it->second.selection;
      active = it->second.main_slot;
    }
  }
  if (!view.revision) {
    view.outputs =
        VisibleOutputs(devices_.display_info_list(), devices_.DisplayStreamCount(), nullptr);
    active = -1;
  }
  auto displays = nlohmann::json::array();
  for (const auto& info : view.outputs)
    displays.push_back(wire::DisplayJson({info.name, info.left, info.top, info.right, info.bottom},
                                         view.revision ? &info.stream : nullptr));
  wire::SetHostDisplays(host, std::move(displays), active, view.revision, view.epoch,
                        selection.target < 0 ? selection.request : 0, selection.accepted);
  if (auto modes = host.find("display_resolutions"); modes != host.end() && modes->is_array()) {
    for (auto it = modes->begin(); it != modes->end();) {
      if (!view.Valid(it->value("display_id", -1)))
        it = modes->erase(it);
      else
        ++it;
    }
  }
}

bool GuiRuntime::CheckDisplayAction(const std::string& id, const RemoteAction& action) {
  std::shared_lock lock(connection_status_mutex_);
  const auto found = controller_displays_.find(id);
  if (found == controller_displays_.end()) return false;
  const auto& sub = found->second;
  const auto& view = sub.view;
  const auto current = [&](int slot) {
    if (slot < 0) return false;
    const auto binding = devices_.CaptureBinding(slot);
    return view.revision ? view.Matches(slot, binding)
                         : binding.stream_id == MakeDisplayStreamId(slot);
  };
  if (action.type == ControlType::display_windows)
    return action.window_displays.empty() ||
           (action.display_revision == view.revision &&
            std::all_of(action.window_displays.begin(), action.window_displays.end(), current));
  int slot = sub.main_slot;
  if (action.type == ControlType::mouse && action.mouse_display >= 0) slot = action.mouse_display;
  if (action.type == ControlType::touch_frame) slot = action.touch_display;
  if (action.type == ControlType::display_resolution) slot = action.resolution_change.display_id;
  if (action.type == ControlType::display_id) slot = action.d;
  if (!current(slot)) return false;
  if (!view.revision) return true;
  if (!action.binding || !view.Valid(slot, action.binding)) return false;
  if (action.type == ControlType::display_id)
    return action.selection_request && action.display_revision &&
           action.display_revision <= view.revision;
  return action.display_revision == view.revision && action.view_epoch == view.epoch &&
         (action.type == ControlType::display_resolution ||
          (sub.selection.target < 0 && sub.Wants(slot)));
}

}  // namespace crossdesk
#endif
