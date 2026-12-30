#include "features/devices/session_device_manager.h"

#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_timer.h>

#include <display_stream_id.h>
#include <remote_action.h>
#include <system_audio_format.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <string_view>
#include <utility>

#include "device_controller_factory.h"
#include "screen_capturer_factory.h"
#include "platform.h"
#include "rd_log.h"
#include "runtime/gui_runtime.h"
#include "runtime/privacy_session_policy.h"
#include "speaker_capturer_factory.h"
#ifdef __APPLE__
#include "platform/macos/input/keyboard/keyboard_capturer.h"
#endif
#if defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/common/wayland_portal_shared.h"
#include "platform/linux/input/keyboard/keyboard_capturer.h"
#include "platform/linux/input/mouse/mouse_controller.h"
#include "platform/linux/screen_capturer/screen_capturer_linux.h"
#include "platform/linux/screen_capturer/screen_capturer_x11.h"
#include "platform/linux/x11_greeter.h"
#include "platform/linux/x11_session.h"
#endif
#ifdef _WIN32
#include <nlohmann/json.hpp>
#include "platform/windows/input/keyboard/keyboard_capturer.h"
#include "platform/windows/input/mouse/mouse_controller.h"
#include "platform/windows/input/windows_input_injector.h"
#include "platform/windows/privacy/privacy_display_off.h"
#include "platform/windows/screen_capturer/screen_capturer_win.h"
#include "platform/windows/service/interactive_desktop.h"
#include "service_host.h"
#include "session_helper_shared.h"
#endif

namespace crossdesk {
namespace {

#ifdef _WIN32
// Only these buttons need native release reconciliation (see ApplyRemoteMouse).
constexpr std::array<int, kMouseButtonCount> kButtonKeys{0, VK_RBUTTON, 0, VK_XBUTTON1, VK_XBUTTON2};

int ServiceMouseFlag(MouseFlag flag) {
  switch (flag) {
    case MouseFlag::back_down: return kServiceBackDown;
    case MouseFlag::back_up: return kServiceBackUp;
    case MouseFlag::forward_down: return kServiceForwardDown;
    case MouseFlag::forward_up: return kServiceForwardUp;
    default: return static_cast<int>(flag);  // Legacy IPC and wire codes 0..8 match.
  }
}
#endif

constexpr auto kFrameDeadlineTolerance = std::chrono::milliseconds(1);
#if defined(_WIN32) || defined(__OHOS__) || defined(__APPLE__)
constexpr auto kKeyboardCaptureRetryDelay = std::chrono::seconds(1);
#endif

} // namespace

// Capture workers must be able to stop even if the UI cannot pump TickLan().
// They only inspect RTC's atomic session flags, never the UI's maps or peer.
struct SessionDeviceManager::CaptureDemand {
  struct Controller {
    std::weak_ptr<lan::Session> direct;
    bool mirrored;
  };
  std::mutex mutex;
  std::map<std::string, Controller> controllers;

  bool Needed(bool video) {
    std::lock_guard lock(mutex);
    for (const auto& [id, controller] : controllers) {
      if (video && controller.mirrored) continue;
      if (!id.starts_with("lan/")) return true;
      if (auto session = controller.direct.lock(); session && session->DataAllowed()) return true;
    }
    return false;
  }
};

void SessionDeviceManager::OnControllerConnectionsChanged(
    const std::string& id, std::weak_ptr<lan::Session> direct) {
  cursor_capture_dirty_.store(true, std::memory_order_relaxed);
  const auto it = owner_.connection_status_.find(id);
  const bool connected = it != owner_.connection_status_.end() &&
                         it->second == MiniRtcConnectionConnected;
  const bool mirrored = connected && owner_.UsesHostMirror(id);
  std::lock_guard lock(capture_demand_->mutex);
  if (connected) {
    capture_demand_->controllers[id] = {std::move(direct), mirrored};
  } else if (capture_demand_->controllers.erase(id) && capture_demand_->controllers.empty()) {
#if defined(__linux__) && !defined(__OHOS__)
    // A reconnect can arrive before the device tick observes an idle host.
    // Each device processes the disconnect outside this lock.
    if (IsWaylandSession()) {
      wayland_share_reset_ = true;
      wayland_keyboard_reset_ = true;
    }
#endif
  }
}

SessionDeviceManager::SessionDeviceManager(GuiRuntime &owner)
    : owner_(owner),
      capture_demand_(std::make_shared<CaptureDemand>()),
      speaker_capture_(
          [] {
            return std::unique_ptr<SpeakerCapturer>(
                SpeakerCapturerFactory().Create());
          },
          [this](unsigned char *data, size_t size, const char *) {
            MiniRtcAudioFrame frame{};
            frame.data = reinterpret_cast<const char *>(data);
            frame.size = size;
            for (const auto& id : owner_.ConnectedControllers())
              owner_.WithController(
                  id, [&](MiniRtcPeerPtr* peer, const std::string& wire) {
                    frame.captured_timestamp = MiniRtcGetSystemTimeMicros(peer);
                    return PeerSendAudioFrameToPeer(peer, &frame,
                                                owner_.audio_label_.c_str(),
                                                wire.data(), wire.size());
                  });
          })
#if defined(__APPLE__) || defined(_WIN32)
      , remote_mouse_buttons_([this](const std::string& id) { return owner_.keyboard_.CancelLocalDrag(id); })
#endif
{}

SessionDeviceManager::~SessionDeviceManager() { speaker_capture_.Shutdown(); }

#ifdef _WIN32
void SessionDeviceManager::ObserveWindowKeyRelease(const MSG& message) {
  if (auto* capture = dynamic_cast<PlatformKeyboardCapturer*>(keyboard_capturer_))
    capture->ObserveWindowKeyRelease(message);
}

bool SessionDeviceManager::OwnsNativeCursor() const {
  const auto* windows = dynamic_cast<ScreenCapturerWin*>(screen_capturer_);
  return windows && windows->OwnsNativeCursor();
}
void SessionDeviceManager::SetNativeCursorPolicy(bool default_enabled, bool current_enabled) {
  owner_.host_cursor_default_ = default_enabled;
  owner_.host_cursor_preference_ = current_enabled;
  if (auto* windows = dynamic_cast<ScreenCapturerWin*>(screen_capturer_))
    windows->SetNativeCursorPolicy(default_enabled, current_enabled);
}
#endif

bool SessionDeviceManager::ShouldSendCapturedFrame(
    std::chrono::steady_clock::time_point now, int fps) {
  const auto interval =
      std::chrono::nanoseconds(std::chrono::seconds(1)) / (fps > 0 ? fps : 1);
  if (next_frame_deadline_ == std::chrono::steady_clock::time_point{}) {
    next_frame_deadline_ = now;
  }
  if (now + kFrameDeadlineTolerance < next_frame_deadline_) {
    return false;
  }
  next_frame_deadline_ += interval;
  if (next_frame_deadline_ <= now) {
    next_frame_deadline_ = now + interval;
  }
  return true;
}

void SessionDeviceManager::ResetCaptureMetrics() {
  std::lock_guard<std::mutex> lock(capture_metrics_mutex_);
  ++capture_metrics_generation_;
  capture_metrics_started_ = last_capture_callback_ = {};
  capture_callbacks_ = capture_rate_drops_ = capture_forwarded_ = 0;
  capture_secure_callbacks_ = 0;
  capture_send_errors_ = 0;
  capture_max_gap_us_ = capture_send_us_ = capture_max_send_us_ = 0;
}

uint64_t SessionDeviceManager::RecordCaptureCadence(
    std::chrono::steady_clock::time_point now, int fps,
    bool from_secure_desktop) {
  std::lock_guard<std::mutex> lock(capture_metrics_mutex_);
  if (capture_metrics_started_ == std::chrono::steady_clock::time_point{})
    capture_metrics_started_ = now;
  const auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(
                              now - capture_metrics_started_)
                              .count();
  if (elapsed_us >= 2000000) {
    if (capture_callbacks_) {
      const char* source = capture_secure_callbacks_ == 0 ? "normal_desktop"
                           : capture_secure_callbacks_ == capture_callbacks_
                               ? "secure_desktop"
                               : "mixed";
      LOG_DEBUG(
          "Capture delivery: source={} normal_callbacks={} secure_callbacks={} "
          "target_fps={} input_fps={:.2f} "
          "forwarded_fps={:.2f} callbacks={} rate_dropped={} "
          "forwarded={} send_errors={} max_callback_gap_us={} "
          "send_avg_us={} send_max_us={} window_ms={}",
          source, capture_callbacks_ - capture_secure_callbacks_,
          capture_secure_callbacks_, fps,
          capture_callbacks_ * 1000000.0 / elapsed_us,
          capture_forwarded_ * 1000000.0 / elapsed_us, capture_callbacks_,
          capture_rate_drops_, capture_forwarded_, capture_send_errors_,
          capture_max_gap_us_, capture_forwarded_ ? capture_send_us_ / capture_forwarded_ : 0,
          capture_max_send_us_, elapsed_us / 1000);
    }
    capture_metrics_started_ = now;
    capture_callbacks_ = capture_rate_drops_ = capture_forwarded_ = 0;
    capture_secure_callbacks_ = 0;
    capture_send_errors_ = 0;
    capture_max_gap_us_ = capture_send_us_ = capture_max_send_us_ = 0;
  }
  if (last_capture_callback_ != std::chrono::steady_clock::time_point{}) {
    capture_max_gap_us_ =
        std::max<int64_t>(capture_max_gap_us_,
                          std::chrono::duration_cast<std::chrono::microseconds>(
                              now - last_capture_callback_)
                              .count());
  }
  last_capture_callback_ = std::max(last_capture_callback_, now);
  ++capture_callbacks_;
  if (from_secure_desktop) ++capture_secure_callbacks_;
  return capture_metrics_generation_;
}

void SessionDeviceManager::Initialize() {
#ifdef _WIN32
  // Audio can be requested by a transport callback before the first UI tick.
  UpdateSpeakerCaptureOptions({});
#endif
#ifdef __APPLE__
  mac_keyboard_source_.Refresh(false);
#endif
  screen_capturer_factory_ = new ScreenCapturerFactory();
  device_controller_factory_ = new DeviceControllerFactory();
#if defined(__linux__) && !defined(__OHOS__)
  if (owner_.x11_host_) {
    keyboard_capturer_ = owner_.x11_host_->Keyboard();
    return;
  }
#endif
  keyboard_capturer_ =
      static_cast<KeyboardCapturer *>(device_controller_factory_->Create(
          DeviceControllerFactory::Device::Keyboard));
#if defined(__linux__) && !defined(__OHOS__)
  if (auto* capture = dynamic_cast<PlatformKeyboardCapturer*>(keyboard_capturer_))
    capture->SetWaylandCancellation(&wayland_keyboard_reset_);
#endif
  if (keyboard_capturer_) {
    keyboard_capturer_->SetTextCallback([this](std::string text) {
      if (captured_keyboard_inputs_.PushText(std::move(text)) && keyboard_wakeup_)
        keyboard_wakeup_();
    });
  }
#ifdef __APPLE__
  if (auto* capture = dynamic_cast<PlatformKeyboardCapturer*>(keyboard_capturer_)) {
    capture->SetSystemKeyCallback([this](MacSystemKey key) {
      // UpdateMacRelayTarget identifies a single, controllable Windows host.
      if (!owner_.keyboard_.MacRelayActive()) return false;
      if (captured_keyboard_inputs_.PushSystemKey(key) && keyboard_wakeup_)
        keyboard_wakeup_();
      return true;
    });
  }
#endif
}

int SessionDeviceManager::EnsureCaptureReady() {
  return screen_capturer_ ? 0 : InitializeScreenCapturer();
}

int SessionDeviceManager::InitializeScreenCapturer() {
#ifdef __APPLE__
  if (!owner_.EnsureMacScreenRecordingPermission()) {
    return -1;
  }
  headless_display_.Update(owner_.config_center_->IsAutoVirtualDisplay(), false);
#endif

#if defined(__linux__) && !defined(__OHOS__)
  if (!screen_capturer_ && owner_.x11_host_)
    screen_capturer_ = owner_.x11_host_->Capture();
#endif
  if (!screen_capturer_) {
    screen_capturer_ =
        static_cast<ScreenCapturer *>(screen_capturer_factory_->Create());
  }
  screen_capturer_->SetPrivacyController(&owner_.privacy_);
#if defined(__linux__) && !defined(__OHOS__)
  if (owner_.greeter_) static_cast<ScreenCapturerLinux*>(screen_capturer_)->RequireX11();
  wayland_portal_capture_ = IsWaylandSession();
  static_cast<ScreenCapturerLinux*>(screen_capturer_)->SetWaylandShareEndedCallback([this] {
    // Order the failure with admissions, before PipeWire and portal cleanup.
    // Sampling on the next UI tick could include a controller that reconnected.
    std::shared_lock lock(owner_.connection_status_mutex_);
    wayland_failed_epoch_ = owner_.next_controller_connection_epoch_;
    wayland_keyboard_reset_ = true;
  });
#endif
#ifdef _WIN32
  if (auto windows = dynamic_cast<ScreenCapturerWin*>(screen_capturer_)) {
    windows->EnableWebCursorFrames();
    windows->SetCaptureNeeded([demand = capture_demand_] { return demand->Needed(true); });
    windows->SetWaitingForVdd([this] {
      return GuiRuntime::VirtualFollow::WaitingForVdd(owner_.virtual_follow_.phase.load());
    });
    windows->SetUnattendedHost(owner_.unattended_host_);
    windows->SetNativeCursorPolicy(owner_.host_cursor_default_, owner_.host_cursor_preference_);
  }
#endif

  next_frame_deadline_ = {};
  ResetCaptureMetrics();
  const int initial_rate = capture_frame_rate_.load(std::memory_order_relaxed);
  LOG_INFO("Init screen capturer with {} fps", initial_rate);
  SetDisplayInfoList({});
  registered_display_stream_count_ = 0;
  last_video_frame_stream_id_.clear();
  invalid_video_stream_id_logged_ = false;

  const int init_ret = screen_capturer_->Init(
      initial_rate, [this](unsigned char *data, int size, int width, int height,
                       const char *display_name,
                       const MiniRtcNativeVideoFrame *native_frame) {
        if (size == ScreenCapturer::kBackendReset) {
          capture_restart_pending_ = true;
          return;
        }
#if defined(__linux__) && !defined(__OHOS__)
        if (owner_.greeter_ && !owner_.greeter_->Active()) return;
#endif
        // Normal and secure desktop callbacks can overlap during handoff.
        std::lock_guard delivery_lock(capture_delivery_mutex_);
        const int fps = capture_frame_rate_.load(std::memory_order_relaxed);
        const auto now_time = std::chrono::steady_clock::now();
        bool from_secure_desktop = false;
#ifdef _WIN32
        owner_.host_capture_tick_ = SDL_GetTicks();
        from_secure_desktop =
            ScreenCapturerWin::CurrentFrameIsFromSecureDesktop();
#endif
        const uint64_t capture_generation =
            RecordCaptureCadence(now_time, fps, from_secure_desktop);
        const auto stream_count = DisplayStreamCount();
#ifdef __APPLE__
        const std::string stream_id = display_name ? display_name : "";
#else
        const std::string stream_id = ResolveDisplayStreamId(
            display_name, stream_count, -1, last_video_frame_stream_id_);
#endif
        const bool source_changed = from_secure_desktop != last_frame_from_secure_desktop_ ||
                                    stream_id != last_video_frame_stream_id_;
        if (!ShouldSendCapturedFrame(now_time, fps) &&
            !capture_restart_pending_ && !source_changed) {
          std::lock_guard<std::mutex> lock(capture_metrics_mutex_);
          if (capture_generation == capture_metrics_generation_)
            ++capture_rate_drops_;
          return;
        }

#ifdef _WIN32
        // Backend progress, including the isolated-frame acknowledgement,
        // must continue while we withhold transitional desktop frames.
        if (!from_secure_desktop &&
            (owner_.virtual_follow_.phase == GuiRuntime::VirtualFollow::Phase::awaiting_frame ||
             owner_.DeferDisplayPublication())) return;
#elif defined(__APPLE__)
        if (owner_.mac_follow_.pending) return;
#endif

        if (stream_id.empty()) {
          if (!invalid_video_stream_id_logged_) {
            LOG_ERROR(
                "Drop captured frames with an empty or unregistered video "
                "stream id, reported='{}', registered_streams={}",
                display_name ? display_name : "",
                stream_count);
            invalid_video_stream_id_logged_ = true;
          }
          return;
        }
        invalid_video_stream_id_logged_ = false;
        // A late callback from the old output must not be delivered to the
        // new output's subscribers. Detached windows can also use this feed.
        const int slot = owner_.selected_display_.load();
#ifdef __APPLE__
        if (stream_id != CaptureBinding(slot).stream_id) return;
        owner_.UpdateDisplaySelections(slot, stream_id);
#else
        if (stream_id != MakeDisplayStreamId(slot)) return;
#endif
#if defined(__linux__) && !defined(__OHOS__)
        const auto output = ScreenCapturerX11::CurrentFrameOutput();
        if (output != ScreenCapturerX11::FollowOutput()) return;
        if (output) owner_.privacy_.NoteDisplayOffFrame();
        if (owner_.linux_viewport_.pending) {
          owner_.linux_viewport_.frame = DisplayResolution{width, height};
          return;
        }
#endif
        const auto connected_remote_ids = DisplayViewers(slot);
#if defined(__linux__) && !defined(__OHOS__)
        if (wayland_share_reset_) return;
#endif
        if (connected_remote_ids.empty()) return;
        const bool request_keyframe = capture_restart_pending_.exchange(false) || source_changed;
        last_frame_from_secure_desktop_ = from_secure_desktop;

        MiniRtcVideoFrame frame{};
        frame.data = reinterpret_cast<const char *>(data);
        frame.size = size;
        frame.width = width;
        frame.height = height;

        frame.native_frame = native_frame;
        const auto send_started = std::chrono::steady_clock::now();
        uint64_t send_errors = 0;
#ifdef _WIN32
        std::optional<MiniRtcVideoFrame> web_frame;
        bool web_frame_ready = false;
#endif
        for (const std::string &remote_id : connected_remote_ids) {
          if (owner_.UsesHostMirror(remote_id)) continue;
          // Warm/shared capture may already be running for another controller.
          const bool send_frame = owner_.DisplayResolutionsReadyForCapture(remote_id) &&
              owner_.preview_subscriptions_.ShouldSend(remote_id, now_time, stream_id);
          if (!send_frame && !request_keyframe) continue;
#ifndef __OHOS__
          if (send_frame && !from_secure_desktop) owner_.OfferCaretFrame(remote_id, slot, frame);
#endif
          auto* output = &frame;
#ifdef _WIN32
          if (send_frame && PrivacySessionPolicy::IsWebController(remote_id)) {
            if (!web_frame) {
              web_frame = frame;
              auto* windows = static_cast<ScreenCapturerWin*>(screen_capturer_);
              web_frame_ready = windows->PrepareWebCursorFrame(stream_id, *web_frame);
            }
            if (web_frame_ready) output = &*web_frame;
          }
#endif
          if (owner_.WithController(
                  remote_id, [&](MiniRtcPeerPtr* peer, const std::string& wire) {
                    // MiniRTC retains the request until it admits a frame,
                    // including for viewers that skip this preview sample.
                    if (request_keyframe)
                      MiniRtcRequestVideoKeyFrame(peer, stream_id.c_str());
                    if (!send_frame) return 0;
#ifdef _WIN32
                    if (request_keyframe)
                      LOG_DEBUG("Forwarding desktop keyframe request with {} {}x{}",
                                stream_id, width, height);
#endif
                    output->captured_timestamp = MiniRtcGetSystemTimeMicros(peer);
                    return PeerSendVideoFrameToPeer(peer, output, stream_id.c_str(),
                                                    wire.data(), wire.size());
                  }) != 0)
            ++send_errors;
        }
        const auto send_us =
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - send_started)
                .count();
        {
          std::lock_guard<std::mutex> lock(capture_metrics_mutex_);
          // A callback already forwarding during stop/restart belongs to its
          // original window, not the new capture session.
          if (capture_generation == capture_metrics_generation_) {
            ++capture_forwarded_;
            capture_send_errors_ += send_errors;
            capture_send_us_ += send_us;
            capture_max_send_us_ =
                std::max<int64_t>(capture_max_send_us_, send_us);
          }
        }
        last_video_frame_stream_id_ = stream_id;
      });

  if (init_ret == 0) {
    LOG_INFO("Init screen capturer success");
    auto latest_display_info = screen_capturer_->GetDisplayInfoList();
    auto stream_count = latest_display_info.size();
#if defined(__linux__) && !defined(__OHOS__)
    x11_backend_ = std::string_view(screen_capturer_->CaptureMethod()) == "X11";
    wayland_portal_capture_ = static_cast<ScreenCapturerLinux*>(screen_capturer_)->UsesWaylandPortal();
    if (owner_.x11_host_) stream_count = owner_.x11_host_->StreamCount();
#endif
    registered_display_stream_count_ = stream_count;
    SetDisplayInfoList(std::move(latest_display_info));
    return 0;
  }

  LOG_ERROR("Init screen capturer failed");
  screen_capturer_->Destroy();
  delete screen_capturer_;
  screen_capturer_ = nullptr;
#ifdef __APPLE__
  headless_display_.Release();
#endif
  return -1;
}

bool SessionDeviceManager::ShouldCaptureCursor() const {
  std::shared_lock lock(owner_.connection_status_mutex_);
  return std::any_of(owner_.connection_status_.begin(),
                     owner_.connection_status_.end(), [](const auto& entry) {
    return entry.second == MiniRtcConnectionConnected &&
           PrivacySessionPolicy::IsWebController(entry.first);
  });
}

int SessionDeviceManager::StartScreenCapturer() {
#ifdef __APPLE__
  if (!owner_.EnsureMacScreenRecordingPermission()) {
    return -1;
  }
#endif

  if (!screen_capturer_) {
    LOG_INFO("Screen capturer instance missing, recreating before start");
    if (InitializeScreenCapturer() != 0) {
      LOG_ERROR("Recreate screen capturer failed");
      return -1;
    }
  }

  // Clear before sampling, so a change arriving after the sample remains pending.
  cursor_capture_dirty_.store(false, std::memory_order_relaxed);
  const bool show_cursor = ShouldCaptureCursor();
  LOG_INFO("Start screen capturer, show cursor: {}", show_cursor);
  // Start may reuse the initialized backend after a disconnected interval.
  // Begin a new measurement window before it can deliver its first callback.
  ResetCaptureMetrics();
  capture_restart_pending_ = true;
  const int ret = screen_capturer_->Start(show_cursor);
#if defined(__linux__) && !defined(__OHOS__)
  wayland_portal_capture_ = static_cast<ScreenCapturerLinux*>(screen_capturer_)->UsesWaylandPortal();
#endif
  if (ret != 0) {
    LOG_ERROR("Start screen capturer failed: {}", ret);
  }
  return ret;
}

int SessionDeviceManager::StopScreenCapturer() {
  if (screen_capturer_) {
    if (!capture_stop_pending_) LOG_INFO("Stop screen capturer");
#ifdef _WIN32
    const auto result = static_cast<ScreenCapturerWin*>(screen_capturer_)->TryStop();
    capture_stop_pending_ = !result.has_value();
    if (capture_stop_pending_) return 1;
    // The task has ended even if the backend reported a cleanup error.
    if (*result != 0) LOG_WARN("Screen capturer stop failed: {}", *result);
#else
    const int ret = screen_capturer_->Stop();
    if (ret != 0) {
      LOG_WARN("Screen capturer stop failed: {}", ret);
      return ret;
    }
#endif
    LOG_INFO("Screen capturer stopped");
  }
  // Discard the final partial window and callback timestamp after stopping the
  // backend; a late completion cannot contribute to the next generation.
  ResetCaptureMetrics();
  owner_.screen_capturer_is_started_ = false;
  return 0;
}

bool SessionDeviceManager::ReleaseRemoteMouseButtons() {
  return remote_mouse_buttons_.ReleaseAll(
      [this](unsigned mask) { return ReleaseMouseButtonMask(mask); });
}

bool SessionDeviceManager::ReleaseRemoteMouseButtons(const std::string& remote_id,
                                                     unsigned mask, int stale_target) {
  return remote_mouse_buttons_.ReleaseController(
      remote_id, [this](unsigned buttons) { return ReleaseMouseButtonMask(buttons); },
      mask, {}, stale_target);
}

unsigned SessionDeviceManager::ReleaseMouseButtonMask(unsigned mask) {
  unsigned released = mask;
#ifdef _WIN32
  for (unsigned i = 0; i < kMouseButtonCount; ++i)
    if (mask & observed_windows_buttons_ & (1u << i)) ReconcileWindowsButton(i);
#endif
  {
    std::lock_guard lock(mouse_controller_mutex_);
    if (mouse_controller_) released &= mouse_controller_->ReleasePressedButtons(mask);
  }
#ifdef _WIN32
  std::lock_guard lock(service_mouse_mutex_);
  for (unsigned button = 0; button < kMouseButtonCount; ++button) {
    const unsigned bit = 1u << button;
    if (!(service_mouse_buttons_ & mask & bit)) continue;
    const int up = ServiceMouseFlag(kMouseButtonUps[button]);
    auto response = SendCrossDeskSecureDesktopMouseInput(0, 0, 0, up, true);
    auto json = nlohmann::json::parse(response, nullptr, false);
    if (json.is_object() && json.value("error", "") == "unknown_command") {
      // Older services only accept a release at an absolute position.
      response = SendCrossDeskSecureDesktopMouseInput(service_mouse_x_, service_mouse_y_, 0, up, false);
      json = nlohmann::json::parse(response, nullptr, false);
    }
    if (json.is_object() && json.value("ok", false)) {
      service_mouse_buttons_ &= ~bit;
    } else {
      released &= ~bit;
      LOG_WARN("Service mouse button release failed: button={}, response={}",
               button, response);
    }
  }
  observed_windows_buttons_ &= ~released;
#endif
  return released;
}

#ifdef _WIN32
void SessionDeviceManager::ForgetWindowsButton(unsigned bit) {
  // A release through either route ends the press. Repeating the up on
  // disconnect can open a context menu or trigger another navigation.
  observed_windows_buttons_ &= ~bit;
  {
    std::lock_guard lock(mouse_controller_mutex_);
    if (auto* mouse = dynamic_cast<PlatformMouseController*>(mouse_controller_))
      mouse->ForgetPressedButtons(bit);
  }
  std::lock_guard lock(service_mouse_mutex_);
  service_mouse_buttons_ &= ~bit;
}

bool SessionDeviceManager::ReconcileWindowsButton(unsigned index) {
  // A zero async state alone is ambiguous before SendInput reaches the
  // desktop, on the lock screen and when this thread cannot see the input.
  const unsigned bit = 1u << index;
  const int vk = kButtonKeys[index];
  if (!(observed_windows_buttons_ & bit) || GetAsyncKeyState(vk) < 0 ||
      !IsDesktopReceivingInput(GetThreadDesktop(GetCurrentThreadId())) ||
      !IsCurrentSessionUserDesktopActive() || GetAsyncKeyState(vk) < 0)
    return false;
  ForgetWindowsButton(bit);
  return true;
}

InputOutcome SessionDeviceManager::ApplyWindowsButton(
    const std::string& id, MouseFlag flag, int display, const std::function<InputOutcome()>& send) {
  const unsigned index = MouseButtonIndex(flag);
  const unsigned bit = 1u << index;
  return remote_mouse_buttons_.Apply(id, flag, [&] {
    const auto outcome = send();
    if (outcome == InputOutcome::applied) {
      if (IsMouseButtonUp(flag)) ForgetWindowsButton(bit);
      else if (GetAsyncKeyState(kButtonKeys[index]) < 0) observed_windows_buttons_ |= bit;
      else observed_windows_buttons_ &= ~bit;
    }
    return outcome;
  }, [this, index, flag] {
    // A foreground change can deny GetAsyncKeyState even on the active
    // desktop. Keep the owner's explicit RIGHTUP for WM_CONTEXTMENU and
    // reconcile stale presses on the next down or disconnect instead.
    return flag != MouseFlag::right_up && ReconcileWindowsButton(index);
  }, display, [this](unsigned mask) { return ReleaseMouseButtonMask(mask); });
}

std::string SessionDeviceManager::SendServiceMouseCommand(int x, int y, const Mouse& mouse) {
  std::lock_guard lock(service_mouse_mutex_);
  if (!mouse.relative) {
    service_mouse_x_ = x;
    service_mouse_y_ = y;
  }
  const int index = MouseButtonIndex(mouse.flag);
  const unsigned bit = index < 0 ? 0 : 1u << index;
  const bool down = bit && !IsMouseButtonUp(mouse.flag);
  const unsigned previous_buttons = service_mouse_buttons_;
  // A timeout can follow successful injection. Keep downs for disconnect
  // cleanup even if the reply was lost; only clear a confirmed release.
  if (down) service_mouse_buttons_ |= bit;
  int flag = ServiceMouseFlag(mouse.flag);
  int wheel = mouse.s;
  if (mouse.wheel_delta && (mouse.flag == wheel_vertical || mouse.flag == wheel_horizontal)) {
    flag = mouse.flag == wheel_vertical ? kServicePreciseWheelVertical : kServicePreciseWheelHorizontal;
    wheel = mouse.wheel_delta;
  }
  const auto response = SendCrossDeskSecureDesktopMouseInput(x, y, wheel, flag, mouse.relative);
  if (!bit) return response;
  const auto json = nlohmann::json::parse(response, nullptr, false);
  if (!json.is_object()) return response;
  if (down) {
    // These failures precede injection. A repeated down must still
    // preserve any earlier press whose release has not been confirmed.
    const auto error = json.value("error", "");
    if (error == "pipe_unavailable" || error == "pipe_connect_failed" ||
        error == "unknown_command" || error == "invalid_mouse_flag")
      service_mouse_buttons_ = previous_buttons;
  } else if (json.value("ok", false)) {
    service_mouse_buttons_ &= ~bit;
  }
  return response;
}
#endif

void SessionDeviceManager::StartSpeakerCapturer() {
  if (owner_.unattended_host_) return;
  speaker_capture_.SetEnabled(true, [demand = capture_demand_] { return demand->Needed(false); });
}

void SessionDeviceManager::StopSpeakerCapturer() {
  speaker_capture_.SetEnabled(false);
}

std::vector<DisplayInfo> SessionDeviceManager::SyncDisplayInfo() {
  if (!screen_capturer_) return {};
  auto displays = screen_capturer_->GetDisplayInfoList();
  if (displays.empty()) return {};
  // Called every UI tick; replace the shared list only when geometry actually
  // changed so readers on other threads rarely contend for the lock.
#ifdef __APPLE__
  bool release_buttons = false;
  bool cancel_touch = false;
#endif
  {
    std::lock_guard<std::mutex> lock(display_info_mutex_);
    if (extended_display_) {
      const size_t slot = DisplayStreamCount();
      if (slot < displays.size()) displays[slot] = *extended_display_;
      else if (slot == displays.size()) displays.push_back(*extended_display_);
#ifdef __APPLE__
      if (slot < displays.size())
        displays[slot].stream = {extension_binding_, MakeDisplayStreamId(slot)};
#endif
    }
    if (displays == display_info_list_) return displays;
#ifdef __APPLE__
    const size_t selected = owner_.selected_display_.load();
    for (size_t i = 0; i < display_info_list_.size(); ++i) {
      const auto& old = display_info_list_[i];
      if (!old.handle) continue;
      if (i >= displays.size() || old.handle != displays[i].handle ||
          old.left != displays[i].left || old.top != displays[i].top ||
          old.width != displays[i].width || old.height != displays[i].height) {
        cancel_touch = true;
        break;
      }
    }
    release_buttons = selected < display_info_list_.size() &&
                      (selected >= displays.size() ||
                       displays[selected].handle != display_info_list_[selected].handle);
#endif
    display_info_list_ = displays;
  }
#ifdef __APPLE__
  owner_.live_displays_dirty_ = true;
  if (release_buttons) ReleaseRemoteMouseButtons();
#endif
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  // A native mode poll can precede the capture topology callback. Publish
  // the updated geometry even when the next mode list compares equal.
  owner_.display_geometry_changed_ = true;
#endif
  std::lock_guard lock(mouse_controller_mutex_);
  if (mouse_controller_) {
#ifdef __APPLE__
    if (cancel_touch) touch_.Cancel(mouse_controller_);
#else
    touch_.Cancel(mouse_controller_);
#endif
    mouse_controller_->UpdateDisplayInfoList(displays);
  }
  return displays;
}

void SessionDeviceManager::SetDisplayInfoList(std::vector<DisplayInfo> displays) {
  std::lock_guard<std::mutex> lock(display_info_mutex_);
  display_info_list_ = std::move(displays);
}

int SessionDeviceManager::StartMouseController() {
#ifdef __APPLE__
  if (!owner_.EnsureMacAccessibilityPermission()) {
    return -1;
  }
#endif

  if (!device_controller_factory_) {
    LOG_INFO("Device controller factory is nullptr");
    return -1;
  }

#if defined(__linux__) && !defined(__OHOS__)
  const auto* capture = static_cast<ScreenCapturerLinux*>(screen_capturer_);
  const bool shared_portal = capture && capture->UsesWaylandPortal();
  if (shared_portal || IsWaylandSession()) {
    if (!screen_capturer_) {
      return 1;
    }
    if (shared_portal &&
        (!owner_.screen_capturer_is_started_ || capture->WaylandWorkerExited()))
      return 1;
    const auto latest_display_info = screen_capturer_->GetDisplayInfoList();
    if (latest_display_info.empty() ||
        latest_display_info[0].handle == nullptr) {
      return 1;
    }
  }
  if (shared_portal) remote_mouse_buttons_.SetEnabled(false);
#endif

  SyncDisplayInfo();
  std::unique_lock lock(mouse_controller_mutex_);
#if defined(__linux__) && !defined(__OHOS__)
  if (owner_.x11_host_) mouse_controller_ = owner_.x11_host_->Mouse();
  else
#endif
    mouse_controller_ =
        static_cast<MouseController *>(device_controller_factory_->Create(
            DeviceControllerFactory::Device::Mouse));
  if (!mouse_controller_) {
    LOG_ERROR("Create mouse controller failed");
    return -1;
  }

#if defined(__linux__) && !defined(__OHOS__)
  if (shared_portal)
    static_cast<PlatformMouseController*>(mouse_controller_)->RequireSharedWaylandSession();
#endif
  const int init_ret = mouse_controller_->Init(display_info_list());
  if (init_ret != 0) {
    LOG_INFO("Destroy mouse controller");
    mouse_controller_->Destroy();
    delete mouse_controller_;
    mouse_controller_ = nullptr;
  }
#if defined(__linux__) && !defined(__OHOS__)
  // Apply takes the button lock before the controller lock.
  lock.unlock();
  if (init_ret == 0) remote_mouse_buttons_.SetEnabled(true);
#endif
  return init_ret;
}

#if defined(__linux__) && !defined(__OHOS__)
void SessionDeviceManager::PreauthorizeWayland() {
  if (owner_.greeter_ || owner_.x11_host_ || EnsureCaptureReady() != 0) return;
  auto* capture = static_cast<ScreenCapturerLinux*>(screen_capturer_);
  if (!capture->UsesWaylandPortal()) return;
  // Reserve keyboard initialization before the worker can publish a pointer
  // grant. An early key must not start a second prompt on the input thread.
  wayland_keyboard_pending_ = keyboard_capturer_ != nullptr;
  capture->PreauthorizeWayland();
}

void SessionDeviceManager::UpdateWaylandKeyboardAuthorization() {
  if (!wayland_keyboard_pending_) return;
  try {
    if (wayland_keyboard_request_.valid()) {
      if (wayland_keyboard_request_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
      wayland_keyboard_request_.get();
    } else if (!wayland_keyboard_reset_) {
      // ScreenCast and view-only grants never authorize a keyboard request.
      if (!SharedWaylandPointerGranted()) return;
      if (auto* keyboard = dynamic_cast<PlatformKeyboardCapturer*>(keyboard_capturer_)) {
        wayland_keyboard_request_ = std::async(std::launch::async,
            &PlatformKeyboardCapturer::PreauthorizeWaylandInput, keyboard);
        return;
      }
    }
  } catch (const std::exception&) {
    LOG_WARN("Could not prepare Wayland keyboard input at startup");
  }
  wayland_keyboard_pending_ = false;
}

bool SessionDeviceManager::TryDetachEndedWaylandPointer() {
  std::unique_ptr<MouseController> retired;
  {
    // A final D-Bus input call may still be waiting for its reply. Retry on
    // the next UI tick without waiting for the dispatcher's release queue.
    std::unique_lock lock(mouse_controller_mutex_, std::try_to_lock);
    if (!lock) return false;
    auto* mouse = static_cast<PlatformMouseController*>(mouse_controller_);
    if (!mouse || !mouse->InvalidateWaylandSession()) return true;
    retired.reset(std::exchange(mouse_controller_, nullptr));
    touch_ = {};
  }
  // Closing the session discards its button state. Pending releases can
  // finish once they see the old controller and its button owners are gone.
  remote_mouse_buttons_.SetEnabled(false);
  owner_.mouse_controller_is_started_ = false;
  native_touch_available_ = false;
  uses_wayland_pointer_ = false;
  next_touch_probe_ = {};
  return true;
}
#endif

int SessionDeviceManager::StopMouseController(bool force) {
  // The disconnect's display reset can be waiting on the retiring capture
  // backend. Keep dispatching UI events until input and button releases drain.
  if (force) {
    owner_.remote_input_.WaitIdle();
  } else if (owner_.remote_input_.HasPendingWork()) {
    return 1;
  }
  ReleaseRemoteMouseButtons();
  std::lock_guard lock(mouse_controller_mutex_);
  if (mouse_controller_) {
    touch_.Cancel(mouse_controller_);
    mouse_controller_->Destroy();
    touch_ = {};
    delete mouse_controller_;
    mouse_controller_ = nullptr;
  }
  return 0;
}

int SessionDeviceManager::StartKeyboardCapturer() {
#ifndef __APPLE__
  captured_keyboard_inputs_.Clear();
#endif
#if defined(_WIN32) || defined(__OHOS__) || defined(__APPLE__)
  next_keyboard_capture_retry_ =
      std::chrono::steady_clock::now() + kKeyboardCaptureRetryDelay;
#endif

#ifdef _WIN32
  if (!owner_.config_center_->IsGlobalKeyboardHookEnabled()) {
    owner_.keyboard_capturer_uses_window_events_ = true;
    return 0;
  }
  if (auto* capture = dynamic_cast<PlatformKeyboardCapturer*>(keyboard_capturer_)) {
    const auto session = owner_.FindRemoteSession(owner_.controlled_remote_id_);
    const bool local = (GetKeyState(VK_CAPITAL) & 1) != 0;
    capture->SetInitialCapsLock(session ? session->caps_lock_.Resolve(local, true) : local);
  }
#endif
#ifdef __APPLE__
  if (!owner_.EnsureMacAccessibilityPermission()) {
    owner_.keyboard_capturer_uses_window_events_ = true;
    return 0;
  }
#endif

#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  if (auto* capture = dynamic_cast<PlatformKeyboardCapturer*>(keyboard_capturer_))
    capture->SetExpectedFocus(xwayland_keyboard_window_);
  if (owner_.keyboard_.UsesWaylandWindow() ||
      (IsWaylandSession() && !xwayland_keyboard_window_)) {
    owner_.keyboard_capturer_uses_window_events_ = true;
    LOG_INFO("Using Slint window keyboard events in the Wayland session");
    return 0;
  }
#endif

  if (!keyboard_capturer_) {
    owner_.keyboard_capturer_uses_window_events_ = true;
    LOG_WARN(
        "keyboard capturer is nullptr, falling back to Slint keyboard events");
    return 0;
  }

  keyboard_capturer_->SetLocalFullscreenCallback([](void* context) {
    static_cast<SessionDeviceManager*>(context)->RequestFullscreenToggle();
  });
  const int hook_ret = keyboard_capturer_->Hook(
      [](int key_code, bool is_down, uint32_t scan_code, bool extended,
         void *user_ptr) {
        if (user_ptr) {
          auto *devices = static_cast<SessionDeviceManager *>(user_ptr);
          // Native hooks only enqueue; forwarding and logging stay off the
          // hook thread so they cannot trigger LowLevelHooksTimeout.
          if (devices->captured_keyboard_inputs_.Push({key_code, is_down, scan_code, extended}) &&
              devices->keyboard_wakeup_) devices->keyboard_wakeup_();
        }
      },
      this);
  if (hook_ret != 0) {
    keyboard_capturer_->Unhook();
    owner_.keyboard_capturer_uses_window_events_ = true;
    LOG_WARN(
        "Start keyboard capturer failed, falling back to Slint keyboard events");
  } else {
    // The native backend now owns the physical modifier edges. Its queued
    // presses must follow the release of any Shift inferred from window input.
    owner_.keyboard_capturer_uses_window_events_ = false;
    owner_.keyboard_.ReleaseInferredWindowShift();
#ifdef __APPLE__
    MonitorMacWindowKeys();
#endif
    LOG_INFO("Start keyboard capturer with native input");
  }
  return 0;
}

int SessionDeviceManager::StopKeyboardCapturer() {
  owner_.keyboard_capturer_is_started_ = false;
#ifdef __APPLE__
  window_key_monitor_.reset();
  owner_.keyboard_.SetMacRelayTarget({});
  DrainCapturedKeyboardInput();
#endif
  if (keyboard_capturer_) keyboard_capturer_->Unhook();
  // A shortcut queued by the previous window must not toggle its successor.
  fullscreen_toggles_.store(0);
  captured_keyboard_inputs_.Clear();
  if (owner_.keyboard_capturer_uses_window_events_) {
    owner_.keyboard_capturer_uses_window_events_ = false;
    LOG_INFO("Stop keyboard capturer with Slint keyboard backend");
    return 0;
  }

  if (keyboard_capturer_) {
    LOG_INFO("Stop keyboard capturer");
  }
  return 0;
}

int SessionDeviceManager::InitializeAudioOutput() {
  if (output_device_) return 0;
  const auto now = std::chrono::steady_clock::now();
  if (now < next_audio_output_retry_) return -1;
  // A missing/unavailable playback device must not be reopened for every frame.
  next_audio_output_retry_ = now + std::chrono::seconds(1);

  SDL_AudioSpec desired_out{};
  desired_out.freq = system_audio::kSampleRate;
  desired_out.format = SDL_AUDIO_S16;
  desired_out.channels = system_audio::kChannels;

  output_device_ = SDL_OpenAudioDevice(
      SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &desired_out);
  if (!output_device_) {
    // Capture and playback share SDL's audio subsystem. Retry playback on
    // its own schedule without invalidating an active recording stream.
    LOG_ERROR("Failed to open output stream: {}", SDL_GetError());
    return -1;
  }

  if (!SDL_ResumeAudioDevice(output_device_)) {
    LOG_ERROR("Failed to resume output device: {}", SDL_GetError());
    DestroyAudioOutput();
    return -1;
  }
  next_audio_output_retry_ = {};
  return 0;
}

int SessionDeviceManager::DestroyAudioOutput() {
  output_streams_.clear();
  if (output_device_) {
    SDL_CloseAudioDevice(output_device_);
    output_device_ = 0;
  }
  return 0;
}

void SessionDeviceManager::ClearAudio(const std::string& remote_id) {
  const auto found = output_streams_.find(remote_id);
  if (found == output_streams_.end()) return;
  output_streams_.erase(found);
  // An open SDL playback device can keep the Windows audio driver active even
  // without queued samples. Release it when no peer needs playback anymore.
  if (output_streams_.empty()) DestroyAudioOutput();
}

void SessionDeviceManager::PushAudio(const std::string& remote_id,
                                     const char *data, size_t size) {
  if (!data || !system_audio::ValidPcmSize(size) || owner_.unattended_host_) return;
  if (InitializeAudioOutput() != 0) return;
  auto [it, inserted] = output_streams_.try_emplace(remote_id);
  if (inserted && !it->second.Open(output_device_)) {
    LOG_ERROR("Failed to open peer audio stream: {}", SDL_GetError());
    ClearAudio(remote_id);
    return;
  }
  if (!it->second.Push(data, size)) {
    LOG_ERROR("Failed to queue peer audio: {}", SDL_GetError());
    ClearAudio(remote_id);
  }
}

void SessionDeviceManager::RefreshIdleDisplays() {
#ifdef _WIN32
  // The VDD owner ejects asynchronously. Do not negotiate a retiring
  // extension as a physical slot on a quick reconnect.
  auto& worker = owner_.extension_.worker;
  if (worker.valid() && worker.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
    return;
#endif
  bool recreate_peer = false;
  size_t display_count = 0;
  std::shared_lock admission(owner_.connection_status_mutex_, std::defer_lock);
  const auto accept = [&](size_t count) {
#ifdef _WIN32
    if (owner_.has_endpoint_routes_ || owner_.id_router_.HasGuiSessions()) return false;
#endif
    if (owner_.lan_ && owner_.lan_->HasIncomingSession()) return false;
    admission.lock();
    if (!owner_.connection_status_.empty()) return false;
    {
      std::lock_guard lock(owner_.controller_trust_mutex_);
      if (!owner_.controller_trust_.empty()) return false;
    }
    display_count = count;
    // Cloud peers negotiate their registered streams when a viewer joins.
    // Retire only the listening peer, before a new callback can enter.
    recreate_peer = owner_.peer_ && count != DisplayStreamCount();
    return !recreate_peer || owner_.peer_events_->StopAcceptingIfIdle();
  };
  if (!screen_capturer_->RefreshIdleDisplays(accept)) return;
  SyncDisplayInfo();
  registered_display_stream_count_ = display_count;
  owner_.selected_display_ = 0;
  admission.unlock();
  if (recreate_peer) owner_.CloseConnectionPeer();
}

void SessionDeviceManager::UpdateSpeakerCaptureOptions(const std::vector<std::string>& controllers) {
  SpeakerCaptureController::Options options;
  options.mute_local_output = !owner_.unattended_host_ && SpeakerCapturer::SupportsMutedOutput() &&
      owner_.config_center_->IsMuteLocalAudio() && owner_.preview_subscriptions_.WantsAudio(controllers);
#ifdef _WIN32
  options.capture_all_outputs = owner_.config_center_->IsCaptureAllAudioOutputsEnabled();
#endif
  speaker_capture_.SetOptions(options);
}

void SessionDeviceManager::UpdateInteractions(bool window_shortcut_in_progress,
                                              bool gallery_keyboard_active) {
#if defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  uint64_t newest_epoch;
  auto controllers = owner_.ConnectedControllers(&newest_epoch);
#else
  auto controllers = owner_.ConnectedControllers();
#endif
#ifdef __APPLE__
  const bool new_controller = newest_epoch > mac_permission_epoch_;
  if (new_controller) {
    mac_permission_epoch_ = newest_epoch;
    owner_.RefreshMacPermissionStatus(true);
  }
  mac_keyboard_source_.Refresh(!controllers.empty());
#endif
  // The interactive frontend also captures audio for mirrored Windows sessions.
  UpdateSpeakerCaptureOptions(controllers);
  if (owner_.managed_host_frontend_) {
    // The Windows service owns capture for mirrored (non-LAN) controllers.
    std::erase_if(controllers, [this](const auto& id) { return owner_.UsesHostMirror(id); });
  }
  bool capture_needed = !controllers.empty();
  bool defer_display = false;
#ifdef _WIN32
  // Keep the system awake, but only wake the virtual output once the guard
  // has isolated it. A failed or declined activation ends the wait as well.
  defer_display = capture_needed && owner_.WaitingForPrivacyDisplay() &&
                  GetWindowsPrivacyOutputState() != PrivacyOutputState::isolated;
  // Provisioning can fail before the first connection or without producing
  // a frame. Publish changes even when the display list stays empty.
  auto* windows = dynamic_cast<ScreenCapturerWin*>(screen_capturer_);
  const bool unavailable = windows && windows->HeadlessVddUnavailable();
  if (owner_.headless_vdd_unavailable_ != unavailable) {
    owner_.headless_vdd_unavailable_ = unavailable;
    owner_.display_geometry_changed_ = true;
  }
#endif
  // The persistent Windows host owns the idle policy. Its frontend still
  // handles the display and system requests for locally captured LAN sessions.
  screen_sharing_power_.Update(capture_needed, owner_.managed_host_frontend_
      ? KeepAwakeMode::off : owner_.config_center_->GetKeepAwakeMode(), defer_display);

  // Restore the previous session's modes and apply the new controller's saved
  // selections before starting capture or allowing an early input return.
#ifdef __APPLE__
  UpdateLiveDisplays(controllers, new_controller);
#endif
  owner_.HandleDisplayResolutionChanges();
#ifdef _WIN32
  // A worker can have started draining before the UI sees a disconnect.
  // Consume its future even if another controller has already reconnected.
  if (windows && owner_.screen_capturer_is_started_ && !capture_stop_pending_) {
    capture_stop_pending_ = !windows->Running();
    if (!capture_stop_pending_ && cursor_capture_dirty_.load(std::memory_order_relaxed)) {
      cursor_capture_dirty_.store(false, std::memory_order_relaxed);
      windows->SetCursorCapture(ShouldCaptureCursor());
    }
  }
#endif
  const int capture_rate = owner_.preview_subscriptions_.CaptureFrameRate(controllers);
  // Decide on the device thread from the current controllers. Never hold
  // the connection lock across Stop(): the last frame callback also takes it.
#ifdef __APPLE__
  if (screen_capturer_) {
    headless_display_.Update(owner_.config_center_->IsAutoVirtualDisplay(),
                             capture_needed || owner_.screen_capturer_is_started_, capture_rate);
  }
#endif
  bool allow_capture_start = true;
#if defined(__linux__) && !defined(__OHOS__)
  const bool share_was_ended = WaylandShareEnded();
  auto* linux_capture = static_cast<ScreenCapturerLinux*>(screen_capturer_);
  UpdateWaylandKeyboardAuthorization();
  if (wayland_share_reset_) {
    // An old portal cannot reissue a grant. Keep only an already approved
    // share in this process until the user stops sharing or exits.
    if (!linux_capture || !linux_capture->KeepWaylandShare()) {
      if (!TryDetachEndedWaylandPointer()) return;
      if (linux_capture && owner_.screen_capturer_is_started_ && linux_capture->UsesWaylandPortal()) {
        // PipeWire teardown and Session.Close can take several UI ticks.
        linux_capture->RequestWaylandStop();
        if (!linux_capture->WaylandWorkerExited()) return;
        StopScreenCapturer();
        SyncDisplayInfo();
        owner_.privacy_.IdleCaptureStopped();
      }
    }
    wayland_share_reset_ = false;
    return;  // Resample controllers before opening another portal.
  }
  if (linux_capture && linux_capture->WaylandWorkerExited()) {
    if (!TryDetachEndedWaylandPointer()) return;
    // An idle startup grant can be revoked before there is a controller
    // whose disconnect would normally release the keyboard session.
    if (!owner_.screen_capturer_is_started_) {
      if (wayland_keyboard_pending_) return;
      FinishWaylandKeyboardSession();
    }
    StopScreenCapturer();
    SyncDisplayInfo();
    owner_.privacy_.IdleCaptureStopped();
    wayland_share_ended_ = true;
    LOG_WARN("Wayland screen sharing ended; reconnect to request sharing again");
  }
  // A closed or denied portal must not open another consent dialog on each
  // tick. Drain input's reference to the old session before a new admission.
  allow_capture_start = !WaylandShareEnded() ||
      (newest_epoch > wayland_failed_epoch_ && !owner_.mouse_controller_is_started_);
  capture_needed = capture_needed ||
      (owner_.screen_capturer_is_started_ && linux_capture->KeepWaylandShare());
#endif
  if (screen_capturer_ && capture_needed) {
    capture_frame_rate_.store(capture_rate, std::memory_order_relaxed);
    screen_capturer_->SetCaptureFrameRate(capture_rate);
  }
  if (capture_needed && allow_capture_start && !owner_.screen_capturer_is_started_) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= next_capture_start_retry_ &&
        owner_.DisplayResolutionsReadyForCapture()) {
      next_capture_start_retry_ = now + std::chrono::seconds(1);
      if (StartScreenCapturer() == 0) {
        owner_.screen_capturer_is_started_ = true;
        wayland_share_ended_ = false;
        next_capture_start_retry_ = {};
      }
    }
  } else if ((!capture_needed || capture_stop_pending_) && owner_.screen_capturer_is_started_) {
    if (StopScreenCapturer() == 0) owner_.privacy_.IdleCaptureStopped();
  }
  if (!capture_needed && !owner_.screen_capturer_is_started_ && screen_capturer_)
    RefreshIdleDisplays();
  if (!capture_needed) next_capture_start_retry_ = {};
  capture_method_.store(owner_.screen_capturer_is_started_ && !capture_stop_pending_
                            ? screen_capturer_->CaptureMethod() : "");

#if defined(__linux__) && !defined(__OHOS__)
  if (share_was_ended != WaylandShareEnded()) {
    for (const auto& id : controllers)
      if (owner_.IsAuthorizedController(id)) owner_.AnnounceHostCapabilities(id);
  }
  if (owner_.screen_capturer_is_started_) {
    // StartScreenCapturer can create the backend on this tick.
    static_cast<ScreenCapturerLinux*>(screen_capturer_)->SetVideoWanted(
        owner_.ViewportPending() || owner_.preview_subscriptions_.WantsVideo(controllers));
  }
#endif

  UpdateDisplayCaptures();

#if defined(__linux__) && !defined(__OHOS__)
  // Use the same admission snapshot as capture. A late disconnect callback
  // can otherwise clear the mouse request after another controller connected.
  const bool want_mouse = !controllers.empty() && !WaylandInputBlocked() &&
      (!wayland_mouse_failed_epoch_ || newest_epoch > wayland_mouse_failed_epoch_);
#else
  const bool want_mouse = owner_.start_mouse_controller_;
#endif
  if (want_mouse && !owner_.mouse_controller_is_started_) {
    const int result = StartMouseController();
    if (result == 0) owner_.mouse_controller_is_started_ = true;
#if defined(__linux__) && !defined(__OHOS__)
    // A standalone mouse session must not reopen the dialog on every tick.
    if (result == PlatformMouseController::kPortalRefused)
      wayland_mouse_failed_epoch_ = newest_epoch;
#endif
  } else if (!want_mouse &&
             owner_.mouse_controller_is_started_) {
    if (StopMouseController() == 0) owner_.mouse_controller_is_started_ = false;
  }

  // Some hosts grant input permission asynchronously. Only query the OS
  // while serving a controller and avoid probing on every GUI tick.
  const auto now = std::chrono::steady_clock::now();
  if (!owner_.mouse_controller_is_started_) {
    native_touch_available_ = false;
    next_touch_probe_ = {};
  } else if (!controllers.empty() && now >= next_touch_probe_) {
    // An input worker can be inside a native injection call. Keep pumping
    // disconnects and retry this optional probe on the next tick.
    std::unique_lock lock(mouse_controller_mutex_, std::try_to_lock);
    if (lock) {
      next_touch_probe_ = now + std::chrono::seconds(1);
      const bool available = mouse_controller_ && mouse_controller_->SupportsNativeTouch();
      const bool wayland_pointer = mouse_controller_ && mouse_controller_->UsesWaylandPointer();
      if (!available) touch_.Cancel(mouse_controller_);
      lock.unlock();
      const bool touch_changed = native_touch_available_.exchange(available) != available;
      const bool backend_changed = uses_wayland_pointer_.exchange(wayland_pointer) != wayland_pointer;
      if (touch_changed || backend_changed) {
        for (const auto& peer : controllers)
          if (owner_.IsAuthorizedController(peer)) owner_.AnnounceHostCapabilities(peer);
      }
    }
  }

#ifdef _WIN32
  // Sample readiness before syncing: the cached list may still describe the
  // physical output even though the capture thread already saw the IDD frame.
  const bool publish_display = owner_.display_publication_pending_ &&
                               !owner_.WaitingForPrivacyDisplay();
#endif
  if (owner_.screen_capturer_is_started_ && !capture_stop_pending_) {
    const auto displays = SyncDisplayInfo();
#if defined(_WIN32) || defined(__OHOS__) || defined(__linux__)
    std::unique_lock captures_lock(display_captures_mutex_, std::try_to_lock);
    const int active_display = captures_lock && !displays.empty()
                                   ? screen_capturer_->GetCurrentMonitorIndex() : -1;
    if (active_display >= 0 && size_t(active_display) < displays.size()) {
      FollowPrimaryDisplay(active_display);
#ifdef _WIN32
      if (displays[active_display].width <= 0 ||
          displays[active_display].height <= 0)
        ReleaseRemoteMouseButtons();
#endif
    }
#endif
  }

#ifdef _WIN32
  if (owner_.mouse_controller_is_started_ && !controllers.empty()) {
    std::unique_lock lock(mouse_controller_mutex_, std::try_to_lock);
    if (lock && mouse_controller_) touch_.RefreshStationaryContacts(*mouse_controller_, now);
  }
  if (publish_display) {
    capture_restart_pending_ = true;
    owner_.display_publication_pending_ = false;
    if (!controllers.empty()) {
      LOG_INFO("Privacy: resuming desktop video and display geometry");
      for (const auto& id : controllers)
        owner_.AnnounceHostCapabilities(id);
    }
  }
#endif
  const bool input_blocked = owner_.privacy_.Snapshot().input_blocked;
  const bool stream_keyboard_active = owner_.start_keyboard_capturer_ &&
      owner_.focus_on_stream_window_ && !input_blocked;
#ifdef __APPLE__
  UpdateMacRelayTarget(stream_keyboard_active || gallery_keyboard_active);
  if (!controllers.empty()) owner_.SyncMacHostInformation(controllers);
#endif
  if (stream_keyboard_active) {
    // Keep repeats and releases with the window handler that saw the press.
    bool can_start_hook = !window_shortcut_in_progress;
#ifdef _WIN32
    const bool use_hook = owner_.config_center_->IsGlobalKeyboardHookEnabled();
    if (owner_.keyboard_capturer_is_started_ && !owner_.keyboard_capturer_uses_window_events_ &&
        !use_hook) {
      StopKeyboardCapturer();
      owner_.keyboard_.ForceReleasePressedKeys();
    }
    // Keep the window backend while disabled and until its last key-up.
    if (owner_.keyboard_capturer_uses_window_events_ &&
        (!use_hook || owner_.keyboard_.HasPressedKeys())) can_start_hook = false;
#endif
#if defined(_WIN32) || defined(__APPLE__)
    // Slint can receive the first press between gaining focus and this tick.
    if (!owner_.keyboard_capturer_is_started_ && owner_.keyboard_.HasPressedKeys())
      can_start_hook = false;
#endif
#if defined(_WIN32) || defined(__OHOS__) || defined(__APPLE__)
    if (can_start_hook && owner_.keyboard_capturer_is_started_ &&
        owner_.keyboard_capturer_uses_window_events_ && keyboard_capturer_ &&
        now >= next_keyboard_capture_retry_ && keyboard_capturer_->ShouldRetryHook()) {
#ifdef __APPLE__
      // Keep the window backend until its last key-up and a successful install.
      if (owner_.mac_accessibility_permission_granted_ && !owner_.keyboard_.HasPressedKeys()) {
        StartKeyboardCapturer();
      }
#else
      // A transient installation failure or stalled hook must not leave
      // system shortcuts in the window-event fallback until focus changes.
      StopKeyboardCapturer();
      owner_.keyboard_.ForceReleasePressedKeys();
#endif
    }
#endif
    if (can_start_hook && !owner_.keyboard_capturer_is_started_ &&
        StartKeyboardCapturer() == 0) {
      owner_.keyboard_capturer_is_started_ = true;
    }
    if (owner_.keyboard_capturer_is_started_) {
      if (!owner_.keyboard_capturer_uses_window_events_ &&
          (!keyboard_capturer_ || !keyboard_capturer_->IsHookActive())) {
        StopKeyboardCapturer();
        owner_.keyboard_.ForceReleasePressedKeys();
        owner_.keyboard_capturer_uses_window_events_ = true;
        owner_.keyboard_capturer_is_started_ = true;
#if defined(_WIN32) || defined(__OHOS__) || defined(__APPLE__)
        next_keyboard_capture_retry_ =
            std::chrono::steady_clock::now() + kKeyboardCaptureRetryDelay;
#endif
        LOG_WARN("Native keyboard capture stopped; using Slint keyboard events");
      }
    }
#ifdef __APPLE__
    if (auto* capture = dynamic_cast<PlatformKeyboardCapturer*>(keyboard_capturer_))
      capture->FlushPendingCapsLock(now);
    // A held window key may delay installation of the native hook.
    DrainCapturedKeyboardInput();
#else
    if (owner_.keyboard_capturer_is_started_) DrainCapturedKeyboardInput();
#endif
    // Window input remains active while a held key delays the first hook.
    if (owner_.keyboard_capturer_is_started_ || !can_start_hook)
      owner_.keyboard_.SendHeartbeat(false);
  } else if (owner_.keyboard_capturer_is_started_) {
    StopKeyboardCapturer();
    owner_.keyboard_.ForceReleasePressedKeys();
  }

#ifdef __APPLE__
  if (!stream_keyboard_active) DrainCapturedKeyboardInput();
#endif
  // A queued drop can outlive pointer capture and the host's key timeout.
  // Keep only already-forwarded keys alive until the queued release runs.
  const bool waiting_for_paste = !stream_keyboard_active && owner_.focus_on_stream_window_ &&
      owner_.keyboard_.PastePending() && owner_.keyboard_.HasPressedKeys();
  if (!input_blocked && (gallery_keyboard_active || waiting_for_paste))
    owner_.keyboard_.SendHeartbeat(false);
  owner_.keyboard_.CheckRemoteTimeouts();
}

#ifdef __APPLE__
void SessionDeviceManager::UpdateMacRelayTarget(bool active) {
  // DeskHub takes local keys from its window, but relayed keys already carry
  // their original codes and can be sent without starting a native hook.
  std::string relay_target;
  if (active && !owner_.privacy_.Snapshot().input_blocked &&
      owner_.gallery_group_control_id_.empty()) {
    const auto target = owner_.FindRemoteSession(owner_.controlled_remote_id_);
    if (target && !target->view_only_ && target->control_mouse_ && !target->closing_ && target->peer_ &&
        target->connection_status_ ==
            MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
      std::lock_guard lock(target->remote_version_mutex_);
      if (target->remote_platform_ == HostPlatform::Windows)
        relay_target = owner_.controlled_remote_id_;
    }
  }
  owner_.keyboard_.SetMacRelayTarget(relay_target);
}
#endif

void SessionDeviceManager::DrainCapturedKeyboardInput() {
#ifdef _WIN32
  if (auto* capture = dynamic_cast<PlatformKeyboardCapturer*>(keyboard_capturer_);
      capture && capture->IsHookActive())
    capture->DrainPendingInput();
#endif
  const auto inputs = captured_keyboard_inputs_.Drain();
  const bool input_blocked = owner_.privacy_.Snapshot().input_blocked;
  if (inputs.resync) {
    if (input_blocked) return;
    LOG_WARN("Captured keyboard queue overflow; reconciling pressed keys");
    owner_.keyboard_.RecoverCapturedState(inputs);
    return;
  }
  for (const auto& event : inputs.events) {
    if (input_blocked && !(event.key.preserve_metadata && !event.key.is_down)) continue;
    owner_.keyboard_.SendCapturedEvent(event);
  }
}

bool SessionDeviceManager::SupportsTextInput() const {
#if defined(__linux__) && !defined(__OHOS__)
  if (WaylandInputBlocked()) return false;
#endif
  return keyboard_capturer_ && keyboard_capturer_->SupportsTextInput();
}

bool SessionDeviceManager::SendTextCommand(const std::string& text,
                                          const TextInputContext& context) {
#if defined(__linux__) && !defined(__OHOS__)
  if (WaylandInputBlocked() || wayland_keyboard_pending_) return false;
  FinishWaylandKeyboardSession();
#endif
  return keyboard_capturer_ && keyboard_capturer_->SendTextCommand(text, context) == 0;
}

bool SessionDeviceManager::SendKeyboardCommand(int key_code, bool is_down,
                                               uint32_t scan_code,
                                               bool extended) {
#if defined(__linux__) && !defined(__OHOS__)
  if (wayland_keyboard_pending_) return !is_down;
  if (is_down) {
    if (WaylandInputBlocked()) return false;
    FinishWaylandKeyboardSession();
  }
#endif
  return keyboard_capturer_ && keyboard_capturer_->SendKeyboardCommand(
                                   key_code, is_down, scan_code, extended) == 0;
}

#if defined(__linux__) && !defined(__OHOS__)
bool SessionDeviceManager::WaylandInputBlocked() const {
  // Never ask for a separate keyboard grant or use XTest on a view-only
  // share. An outstanding key release may still finish on the old session.
  return wayland_share_reset_ || WaylandShareEnded() ||
         (wayland_portal_capture_ && !SharedWaylandPointerGranted());
}

void SessionDeviceManager::FinishWaylandKeyboardSession() {
  // Leave cancellation set while the startup request owns the keyboard.
  if (wayland_keyboard_pending_ || !wayland_keyboard_reset_.exchange(false)) return;
  if (auto* capture = dynamic_cast<PlatformKeyboardCapturer*>(keyboard_capturer_))
    capture->EndWaylandInput();
}

bool SessionDeviceManager::NeedsKeyRepeatRelease() const {
  auto* capture = dynamic_cast<PlatformKeyboardCapturer*>(keyboard_capturer_);
  return capture && capture->NeedsKeyRepeatRelease();
}
#endif

#ifdef __APPLE__
bool SessionDeviceManager::SendMacKeyboardCommand(const KeyboardKey& key, bool down,
                                                  uint64_t modifiers) {
  auto* capture = dynamic_cast<PlatformKeyboardCapturer*>(keyboard_capturer_);
  return capture && capture->SendKeyWithModifiers(key, down, modifiers) == 0;
}
#endif

bool SessionDeviceManager::ReleaseTouch(const std::string& id) {
  std::lock_guard lock(mouse_controller_mutex_);
  return !touch_.OwnedBy(id) || touch_.Cancel(mouse_controller_);
}

InputOutcome SessionDeviceManager::ApplyTouch(const std::string& id,
                                              const RemoteAction& action, int display) {
  std::lock_guard lock(mouse_controller_mutex_);
  if (action.contacts.empty())
    return !touch_.OwnedBy(id) || touch_.Cancel(mouse_controller_)
               ? InputOutcome::applied : InputOutcome::failed;
#if defined(__linux__) && !defined(__OHOS__)
  if (WaylandInputBlocked()) return InputOutcome::ignored;
#endif
  if (!mouse_controller_ || !native_touch_available_ ||
      (action.contacts.front().pen && !SupportsNativePen()) || display != action.touch_display) return InputOutcome::ignored;
  const auto displays = display_info_list();
  if (display < 0 || size_t(display) >= displays.size() ||
      displays[display].width <= 0 || displays[display].height <= 0) return InputOutcome::ignored;
  return touch_.Apply(*mouse_controller_, id, displays[display], action.contacts);
}

bool SessionDeviceManager::SendMouseCommand(const RemoteAction &action,
                                           int selected_display,
                                           uint64_t modifier_flags) {
  std::lock_guard lock(mouse_controller_mutex_);
#if defined(__linux__) && !defined(__OHOS__)
  if (WaylandInputBlocked()) return false;
#endif
  if (mouse_controller_) {
    return mouse_controller_->SendMouseCommand(action, selected_display, modifier_flags) == 0;
  }
  return false;
}

int SessionDeviceManager::ExtendedDisplaySlot() const {
  std::lock_guard lock(display_info_mutex_);
  return extended_display_ ? static_cast<int>(DisplayStreamCount()) : -1;
}

bool SessionDeviceManager::SetExtendedDisplay(std::optional<DisplayInfo> display) {
  std::lock_guard captures_lock(display_captures_mutex_);
  const int slot = static_cast<int>(DisplayStreamCount());
  const bool removing = !display;
  {
    std::lock_guard lock(display_info_mutex_);
    if (display) {
      if (!screen_capturer_ || !display->handle || display->width <= 0 || display->height <= 0 ||
          slot <= 0 || slot >= kMaxResolutionDisplays ||
          int(display_info_list_.size()) < slot) return false;
      for (int i = 0; i < slot; ++i)
        if (display_info_list_[i].handle == display->handle) return false;
    }
    if (display == extended_display_) return true;
#ifdef __APPLE__
    owner_.live_displays_dirty_ = true;
    if (display && (!extended_display_ || display->handle != extended_display_->handle))
      ++extension_binding_;
#endif
    extended_display_ = std::move(display);
  }
  if (removing) {
    std::erase_if(display_captures_, [slot](const auto& item) { return item.first.slot == slot; });
    std::unique_lock lock(owner_.connection_status_mutex_);
    for (auto& [id, sub] : owner_.controller_displays_) {
#ifdef __APPLE__
      // The per-controller view chooses a fallback from its confirmed streams.
      if (sub.view.revision) continue;
#endif
      if (sub.main_slot == slot) sub.main_slot = owner_.selected_display_.load();
      std::erase(sub.windows, slot);
    }
  }
  SyncDisplayInfo();
  owner_.display_geometry_changed_ = true;
  capture_restart_pending_ = true;
  return true;
}

int SessionDeviceManager::SwitchDisplay(const std::string& remote_id, int display_id) {
  if (!screen_capturer_ || display_id < 0) return -1;
  std::unique_lock captures_lock(display_captures_mutex_);
  const bool extended = display_id == ExtendedDisplaySlot();
#ifdef __APPLE__
  if (CaptureBinding(display_id).stream_id.empty()) return -1;
#else
  if (!extended && size_t(display_id) >= DisplayStreamCount()) return -1;
#endif
  const int primary = owner_.selected_display_.load();
  uint64_t epoch;
  bool separate_cursor;
  bool shared = false;
  {
    std::shared_lock lock(owner_.connection_status_mutex_);
    const auto it = owner_.controller_displays_.find(remote_id);
    if (it == owner_.controller_displays_.end()) return -1;
    if (it->second.main_slot == display_id) return 0;
    separate_cursor = it->second.separate_main_cursor;
    epoch = owner_.controller_connection_epochs_.at(remote_id);
    for (const auto& [id, sub] : owner_.controller_displays_) {
      if (id != remote_id && sub.Wants(primary) && !owner_.UsesHostMirror(id)) {
        shared = true;
        break;
      }
    }
  }
  if (!ReleaseTouch(remote_id)) return -1;
  // Starting or draining a backend may wait for a frame callback. Never
  // hold the connection lock while doing so, or commit to a reconnected ID.
  if (display_id != primary) {
    if (shared || extended) {
      if (!PrepareIndependentDisplay(display_id, separate_cursor)) return -1;
    } else if (SwitchPrimaryDisplay(display_id) != 0) {
      return -1;
    }
  }
  {
    std::unique_lock lock(owner_.connection_status_mutex_);
#if defined(__linux__) && !defined(__OHOS__)
    // A viewer may have joined while SwitchPrimaryDisplay was switching the
    // only X11 capture. It must follow that stream even if the requester left.
    if (owner_.x11_host_ && display_id != primary) {
      for (auto& [_, sub] : owner_.controller_displays_) sub.main_slot = display_id;
      // Confirm actual changes for solo viewers too. Legacy controllers
      // re-send their selection on every host_info, so never echo a no-op.
      owner_.incoming_controllers_changed_ = true;
    }
#endif
    const auto it = owner_.controller_connection_epochs_.find(remote_id);
    if (it == owner_.controller_connection_epochs_.end() || it->second != epoch) return -1;
    owner_.controller_displays_.at(remote_id).main_slot = display_id;
  }
  captures_lock.unlock();
  // Rejoining an already-running stream does not change its capture source.
#ifdef __APPLE__
  const auto stream = CaptureBinding(display_id).stream_id;
#else
  const auto stream = MakeDisplayStreamId(display_id);
#endif
  owner_.WithController(remote_id, [&](MiniRtcPeerPtr* peer, const std::string&) {
    return MiniRtcRequestVideoKeyFrame(peer, stream.c_str());
  });
  return 0;
}

int SessionDeviceManager::SwitchPrimaryDisplay(int slot) {
  // DXGI permits one duplication of an output per process.
  std::erase_if(display_captures_, [slot](const auto& item) { return item.first.slot == slot; });
  if (screen_capturer_->SwitchTo(slot) != 0) return -1;
  owner_.selected_display_ = slot;
  SyncDisplayInfo();
  return 0;
}

void SessionDeviceManager::FollowPrimaryDisplay(int slot) {
  // A backend fallback (e.g. hot unplug) or a last-disconnect reset can
  // change the physical capture without a controller requesting a switch.
  if (owner_.selected_display_ == slot) return;
  std::unique_lock lock(owner_.connection_status_mutex_);
  const int previous = owner_.selected_display_.exchange(slot);
  for (auto& [id, sub] : owner_.controller_displays_)
    if (sub.main_slot == previous) sub.main_slot = slot;
#if defined(__linux__) && !defined(__OHOS__)
  if (owner_.x11_host_ && owner_.controller_displays_.size() > 1)
    owner_.incoming_controllers_changed_ = true;
#endif
}

InputOutcome SessionDeviceManager::ResetToInitialDisplay() {
  if (!screen_capturer_) {
    return InputOutcome::ignored;
  }
  std::lock_guard lock(display_captures_mutex_);
  std::erase_if(display_captures_, [](const auto& item) { return item.first.slot == 0; });
  const int ret = screen_capturer_->ResetToInitialMonitor();
  if (ret != 0) {
    LOG_WARN("Reset to initial display failed, ret={}", ret);
    return InputOutcome::failed;
  }
  // Capture backends start at display 0. Reset the input mapping as well so
  // the next connection cannot show that display while controlling another.
  FollowPrimaryDisplay(0);
  SyncDisplayInfo();
  return InputOutcome::applied;
}

std::vector<DisplayInfo> SessionDeviceManager::display_info_list() const {
  std::lock_guard<std::mutex> lock(display_info_mutex_);
  return display_info_list_;
}

std::vector<HostDisplay> SessionDeviceManager::host_display_list() const {
  const auto snapshot = display_info_list();
  std::vector<HostDisplay> displays;
  displays.reserve(snapshot.size());
  const int extended_slot = ExtendedDisplaySlot();
  for (const auto &display : snapshot) {
    // Keep the native device name for capture, resolution and pointer mapping.
    const auto name = int(displays.size()) == extended_slot ? kCrossDeskVirtualDisplayName : display.name;
#ifdef _WIN32
    // Use the same live, name-checked physical bounds as input mapping while
    // DXGI is rebuilding duplication. Keep the negotiated capture slot order.
    if (const auto bounds = GetWindowsInputDisplayBounds(display)) {
      displays.push_back({name, int(bounds->left), int(bounds->top),
                          int(bounds->right), int(bounds->bottom)});
      continue;
    }
#endif
    displays.push_back({name, display.left, display.top, display.right,
                        display.bottom});
  }
  return displays;
}

void SessionDeviceManager::DestroyDevices() {
#if defined(__linux__) && !defined(__OHOS__)
  wayland_keyboard_reset_ = true;
  if (wayland_keyboard_request_.valid()) wayland_keyboard_request_.wait();
#endif
  {
    std::lock_guard lock(display_captures_mutex_);
    for (auto& [_, capture] : display_captures_)
      if (capture.capturer) capture.capturer->Destroy();
    display_captures_.clear();
  }
  capture_method_.store("");
#if defined(__linux__) && !defined(__OHOS__)
  x11_backend_ = false;
#endif
  wayland_share_ended_ = false;
  capture_stop_pending_ = false;
  owner_.screen_capturer_is_started_ = false;
  screen_sharing_power_.Reset();
  speaker_capture_.Shutdown();
  StopMouseController(true);
  if (screen_capturer_) {
    screen_capturer_->Destroy();
    delete screen_capturer_;
    screen_capturer_ = nullptr;
  }
#ifdef __APPLE__
  headless_display_.Release();
  window_key_monitor_.reset();
#endif
  if (keyboard_capturer_) {
    delete keyboard_capturer_;
    keyboard_capturer_ = nullptr;
  }
}

void SessionDeviceManager::DestroyFactories() {
  delete screen_capturer_factory_;
  screen_capturer_factory_ = nullptr;
  delete device_controller_factory_;
  device_controller_factory_ = nullptr;
}

} // namespace crossdesk
