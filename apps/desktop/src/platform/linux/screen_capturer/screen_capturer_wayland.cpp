#include "screen_capturer_wayland.h"

#include "screen_capturer_wayland_build.h"

#if !CROSSDESK_WAYLAND_BUILD_ENABLED
#error \
    "Wayland capturer requires USE_WAYLAND=true and Wayland development headers"
#endif

#include <chrono>
#include <iterator>
#include <optional>
#include <thread>
#include <utility>

#include "linux_cursor_shape.h"
#include "platform.h"
#include "rd_log.h"
#include "shared_cursor_state.h"
#include "wayland_portal_consent.h"
#include "wayland_portal_shared.h"

namespace crossdesk {

namespace {

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

struct PipeWireRecoveryConfig {
  ScreenCapturerWayland::PipeWireConnectMode mode;
  bool relaxed_connect = false;
};

constexpr auto kPortalPollInterval = std::chrono::milliseconds(50);
constexpr auto kPipeWireCloseSettleDelay = std::chrono::milliseconds(200);

}  // namespace

ScreenCapturerWayland::ScreenCapturerWayland(std::function<void()> on_share_ended)
    : on_share_ended_(std::move(on_share_ended)),
      cursor_theme_matcher_(std::make_unique<LinuxCursorThemeMatcher>()) {}

ScreenCapturerWayland::~ScreenCapturerWayland() { Destroy(); }

int ScreenCapturerWayland::Init(const int fps, cb_desktop_data cb) {
  Destroy();

  if (!IsWaylandSession()) {
    LOG_ERROR("Wayland screen capturer requires a Wayland session");
    return -1;
  }

  if (!cb) {
    LOG_ERROR("Wayland screen capturer callback is null");
    return -1;
  }

  if (!CheckPortalAvailability()) {
    LOG_ERROR("xdg-desktop-portal screencast service is unavailable");
    return -1;
  }

  if (!EnsurePipeWireRuntimeAvailable()) {
    LOG_ERROR("Wayland screen capturer requires PipeWire 0.3 runtime");
    return -1;
  }

  fps_ = fps > 0 ? fps : 60;
  callback_ = cb;
  pointer_granted_ = false;
  shared_session_registered_ = false;
  cursor_metadata_enabled_ = false;
  cursor_metadata_seen_ = false;
  cursor_metadata_missing_buffers_ = 0;
  ClearSharedCursorState();
  display_info_list_.clear();
  display_info_list_.push_back(
      DisplayInfo(display_name_, 0, 0, kFallbackWidth, kFallbackHeight));
  monitor_index_ = 0;
  initial_monitor_index_ = 0;
  frame_width_ = kFallbackWidth;
  frame_height_ = kFallbackHeight;
  frame_stride_ = kFallbackWidth * 4;
  logical_width_ = kFallbackWidth;
  logical_height_ = kFallbackHeight;
  return 0;
}

int ScreenCapturerWayland::Destroy() {
  Stop();
  nv12_.clear();
  display_info_list_.clear();
  callback_ = nullptr;
  return 0;
}

void ScreenCapturerWayland::Preauthorize() {
  if (running_ || waiting_for_controller_) return;
  waiting_for_controller_ = true;
  StartWorker(false);
}

int ScreenCapturerWayland::Start(bool show_cursor) {
  // A controller can arrive while the desktop is still showing the prompt.
  // Let the same worker finish it, including reporting any refusal.
  if (waiting_for_controller_.exchange(false) || running_) return 0;
  StartWorker(show_cursor);
  return 0;
}

void ScreenCapturerWayland::StartWorker(bool show_cursor) {
  if (thread_.joinable()) thread_.join();
  worker_exited_ = false;
  legacy_share_ = false;
  show_cursor_ = show_cursor;
  cursor_metadata_enabled_ = false;
  cursor_metadata_seen_ = false;
  cursor_metadata_missing_buffers_ = 0;
  // Claim the native cursor source before portal negotiation. Unknown data
  // must not fall through to an unrelated XWayland cursor while we wait.
  PublishSharedCursorState(CursorRenderMode::unknown, RemoteCursorShape::none);
  paused_ = false;
  pipewire_node_id_ = 0;
  UpdateDisplayGeometry(
      logical_width_ > 0 ? logical_width_ : kFallbackWidth,
      logical_height_ > 0 ? logical_height_ : kFallbackHeight);
  running_ = true;
  thread_ = std::thread([this]() {
    Run();
    worker_exited_ = true;  // Portal and PipeWire teardown are complete.
  });
}

int ScreenCapturerWayland::Stop() {
  running_ = false;
  if (thread_.joinable()) {
    thread_.join();
  }
  waiting_for_controller_ = false;
  worker_exited_ = false;
  pipewire_node_id_ = 0;
  cursor_metadata_enabled_ = false;
  cursor_metadata_seen_ = false;
  cursor_metadata_missing_buffers_ = 0;
  ClearSharedCursorState();
  UpdateDisplayGeometry(
      logical_width_ > 0 ? logical_width_ : kFallbackWidth,
      logical_height_ > 0 ? logical_height_ : kFallbackHeight);
  return 0;
}

int ScreenCapturerWayland::Pause([[maybe_unused]] int monitor_index) {
  paused_ = true;
  return 0;
}

int ScreenCapturerWayland::Resume([[maybe_unused]] int monitor_index) {
  paused_ = false;
  return 0;
}

int ScreenCapturerWayland::SwitchTo(int monitor_index) {
  if (monitor_index != 0) {
    LOG_WARN("Wayland screencast currently supports one logical display");
    return -1;
  }

  monitor_index_ = 0;
  return 0;
}

int ScreenCapturerWayland::ResetToInitialMonitor() {
  monitor_index_ = initial_monitor_index_;
  return 0;
}

std::vector<DisplayInfo> ScreenCapturerWayland::GetDisplayInfoList() {
  std::lock_guard lock(display_info_mutex_);
  auto displays = display_info_list_;
  if (!displays.empty() && displays.front().handle) {
    auto& display = displays.front();
    const auto stream = SharedWaylandStream(reinterpret_cast<uintptr_t>(display.handle));
    if (stream.width > 0 && stream.height > 0) {
      display.right = display.width = stream.width;
      display.bottom = display.height = stream.height;
    }
  }
  return displays;
}

void ScreenCapturerWayland::Run() {
  // Portal setup can prompt the user. Only request it once per start.
  std::optional<WaylandPortalClosedWatch> closed;
  if (ConnectSessionBus()) {
    portals_ = QueryWaylandPortals(dbus_connection_);
    bool missing = false;
    bool created = running_ && CreatePortalSession(&missing);
    // Some older brokers do not expose interface properties. Only a missing
    // method permits changing portals, never a refused or cancelled request.
    if (!created && running_ && !portals_.ScreenOnly() && missing) {
      portals_.remote_missing = true;
      created = CreatePortalSession(nullptr);
    }
    if (created && running_) {
      closed.emplace(dbus_connection_, session_handle_);
      PortalConsent consent(PortalScope::Sharing);
      if ((portals_.ScreenOnly() || SelectPortalDevices(consent)) &&
          running_ && SelectPortalSource(consent) && running_ && StartPortalSession(consent)) {
        legacy_share_ = !portals_.CanRememberScreen();
        // Keep the grant live and observe revocation without opening a
        // PipeWire remote or receiving any frames before the first viewer.
        while (running_ && waiting_for_controller_ && !closed->Poll())
          std::this_thread::sleep_for(kPortalPollInterval);
        if (running_ && !waiting_for_controller_) RunPipeWire(*closed);
      }
    }
  }
  // A controller arriving during teardown belongs to the next portal session.
  if (running_.exchange(false) && on_share_ended_) on_share_ended_();
  closed.reset();
  CleanupPipeWire();
  if (!session_handle_.empty()) {
    std::this_thread::sleep_for(kPipeWireCloseSettleDelay);
  }
  ClosePortalSession();
  CleanupDbus();
}

void ScreenCapturerWayland::RunPipeWire(WaylandPortalClosedWatch& closed) {
  static constexpr PipeWireRecoveryConfig kRecoveryConfigs[] = {
      {PipeWireConnectMode::kTargetObject, false},
      {PipeWireConnectMode::kAny, true},
      {PipeWireConnectMode::kNodeId, false},
      {PipeWireConnectMode::kNodeId, true},
  };

  for (size_t i = 0; i < std::size(kRecoveryConfigs); ++i) {
    const auto& config = kRecoveryConfigs[i];
    if (!running_ || closed.Poll() || !OpenPipeWireRemote()) break;
    pipewire_failed_ = false;
    if (SetupPipeWireStream(config.relaxed_connect, config.mode)) {
      while (running_ && !pipewire_failed_ && !closed.Poll()) {
        // Damage-driven compositors can stay silent after their first image.
        if (!paused_ && !pipewire_has_frame_) {
          const auto elapsed = NowMs() - pipewire_stream_start_ms_.load();
          const bool format_ready = pipewire_format_ready_.load();
          if (elapsed > (format_ready ? 4000 : 1200)) {
            LOG_WARN("Wayland capture timed out waiting for {}",
                     format_ready ? "first frame" : "video format");
            break;
          }
        }
        // Wait outside libdbus so mouse input can use the shared connection.
        std::this_thread::sleep_for(kPortalPollInterval);
      }
    }
    if (!running_ || closed.Poll()) break;
    LOG_WARN("Wayland PipeWire connection attempt failed (mode={}, relaxed={})",
             static_cast<int>(config.mode), config.relaxed_connect);
    // Only intermediate attempts clean up here. Run reports a terminal
    // failure before waiting for the PipeWire loop to drain.
    if (i + 1 < std::size(kRecoveryConfigs)) CleanupPipeWire();
  }
}

}  // namespace crossdesk
