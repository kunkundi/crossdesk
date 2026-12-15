#include "features/devices/session_device_manager.h"

#include <algorithm>
#include <set>

#include <display_stream_id.h>
#include "platform.h"
#include "rd_log.h"
#include "runtime/gui_runtime.h"
#include "screen_capturer.h"

#if defined(_WIN32)
#include "interactive_desktop.h"
#include "platform/windows/privacy/privacy_display_off.h"
#include "platform/windows/screen_capturer/captured_cursor_state.h"
#include "platform/windows/screen_capturer/screen_capturer_dxgi.h"
#include "platform/windows/screen_capturer/screen_capturer_gdi.h"
#include "platform/windows/screen_capturer/wgc_plugin_capturer.h"
#elif defined(__APPLE__)
#include "platform/macos/privacy/privacy_capture_state.h"
#include "platform/macos/screen_capturer/screen_capturer_sck.h"
#elif defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/screen_capturer/screen_capturer_x11.h"
#endif

namespace crossdesk {
namespace {

std::optional<uint64_t> DisplayWindowCaptureRevision(const PrivacyController& privacy) {
#if defined(__APPLE__)
  return MacDisplayWindowCaptureRevision(privacy.Engaged());
#elif defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
  // Windows excludes its covers from capture. X11 blanks the output gamma
  // ramps after the framebuffer read by the capturer.
  return 0;
#else
  return std::nullopt;
#endif
}

#ifdef _WIN32
bool PhysicalDisplayCaptureAvailable() {
  // The privacy guard can run in the frontend while the service owns capture.
  return GetWindowsPrivacyOutputState() == PrivacyOutputState::inactive &&
         IsCurrentSessionUserDesktopActive();
}
#endif

std::unique_ptr<ScreenCapturer> CreateDisplayCapture() {
#if defined(_WIN32)
  return std::make_unique<ScreenCapturerGdi>();
#elif defined(__APPLE__)
  return std::make_unique<ScreenCapturerSck>();
#elif defined(__linux__) && !defined(__OHOS__)
  return std::make_unique<ScreenCapturerX11>();
#else
  return nullptr;
#endif
}

}  // namespace

#ifdef _WIN32
SessionDeviceManager::DisplayCapture::Source::~Source() {
  if (embedded) SharedCapturedCursorState().UpdateIndependent(false, cursor_monitor);
}
#endif

bool SessionDeviceManager::SupportsDisplayWindows() const {
#if defined(__linux__) && !defined(__OHOS__)
  return !IsWaylandSession();
#elif defined(_WIN32) || defined(__APPLE__)
  return true;
#else
  return false;
#endif
}

void SessionDeviceManager::UpdateDisplayCaptures(const std::vector<std::string>& controllers) {
  // The input thread can be resetting the display against a draining backend.
  // Retry next frame instead of blocking the UI and LAN session pump.
  std::unique_lock captures_lock(display_captures_mutex_, std::try_to_lock);
  if (!captures_lock) return;
  std::set<DisplayCaptureKey> requested;
  const auto revision = DisplayWindowCaptureRevision(owner_.privacy_);
  if (owner_.screen_capturer_is_started_ && !capture_stop_pending_ && revision) {
    std::shared_lock lock(owner_.connection_status_mutex_);
    for (const auto& id : controllers) {
      const auto it = owner_.controller_display_windows_.find(id);
      if (it == owner_.controller_display_windows_.end()) continue;
      for (int slot : it->second.slots) {
        if (slot != owner_.selected_display_.load())
          requested.insert({slot, it->second.separate_cursor, *revision});
      }
    }
  }

  if (requested.empty() && display_captures_.empty()) return;
#ifdef _WIN32
  if (!requested.empty() && (owner_.DeferDisplayPublication() || !PhysicalDisplayCaptureAvailable()))
    requested.clear();
#endif
  const auto displays = display_info_list();
  std::erase_if(requested, [&](DisplayCaptureKey key) {
    const int slot = key.slot;
    return slot < 0 || size_t(slot) >= displays.size() ||
           size_t(slot) >= registered_display_stream_count_.load() ||
           !displays[slot].handle || displays[slot].width <= 0 || displays[slot].height <= 0;
  });
#ifdef _WIN32
  // DuplicateOutput allows one owner per process/output. Give the native
  // stream that duplication when a Web viewer also requests this display.
  const auto prefer_dxgi = [&](DisplayCaptureKey key) {
    return key.separate_cursor || !requested.contains({key.slot, true});
  };
#endif
  for (auto it = display_captures_.begin(); it != display_captures_.end();) {
    bool keep = requested.contains(it->first) && it->second.target == displays[it->first.slot];
#ifdef _WIN32
    keep = keep && it->second.prefer_dxgi == prefer_dxgi(it->first);
#endif
    if (keep) {
      ++it;
      continue;
    }
    if (it->second.capturer) it->second.capturer->Destroy();
    it = display_captures_.erase(it);
  }

  for (const auto key : requested) {
    const int slot = key.slot;
    auto& capture = display_captures_[key];
    const auto now = std::chrono::steady_clock::now();
#ifdef _WIN32
    auto* dxgi = dynamic_cast<ScreenCapturerDxgi*>(capture.capturer.get());
    auto* wgc = dynamic_cast<WgcPluginCapturer*>(capture.capturer.get());
    if (dxgi || wgc) {
      const auto fallback = dxgi ? dxgi->RequestedFallback() : ScreenCaptureMethod::Auto;
      const auto last = capture.source->last_frame.load();
      const bool stalled = (dxgi || (wgc && wgc->ReportsIdleFrames())) &&
          now - last >= 3 * ScreenCapturer::kIdleRefreshInterval;
      if (!stalled && last != std::chrono::steady_clock::time_point{} &&
          fallback == ScreenCaptureMethod::Auto) continue;

      const bool try_wgc = dxgi && fallback != ScreenCaptureMethod::Gdi;
      capture.capturer.reset();
      capture.source.reset();
      capture.retry_at = now + std::chrono::seconds(2);
      if (try_wgc && StartDisplayWindowCapture(key, capture, WgcPluginCapturer::Create(&capture_frame_rate_),
                                               capture_frame_rate_.load())) continue;
      StartDisplayWindowCapture(key, capture, CreateDisplayCapture(), 30);
      continue;
    }
#endif
    if (capture.capturer || now < capture.retry_at) continue;
    capture.target = displays[slot];
    capture.retry_at = now + std::chrono::seconds(2);
#ifdef _WIN32
    capture.prefer_dxgi = prefer_dxgi(key);
    if (capture.prefer_dxgi &&
        StartDisplayWindowCapture(key, capture, std::make_unique<ScreenCapturerDxgi>(&capture_frame_rate_),
                                  capture_frame_rate_.load())) continue;
    if (StartDisplayWindowCapture(key, capture, WgcPluginCapturer::Create(&capture_frame_rate_),
                                  capture_frame_rate_.load())) continue;
    LOG_WARN("Independent capture falling back to GDI on {}", MakeDisplayStreamId(slot));
#endif
    if (!StartDisplayWindowCapture(key, capture, CreateDisplayCapture(), 30))
      LOG_WARN("Could not start independent capture for {}", MakeDisplayStreamId(slot));
  }
}

bool SessionDeviceManager::StartDisplayWindowCapture(
    DisplayCaptureKey key, DisplayCapture& capture, std::unique_ptr<ScreenCapturer> backend, int fps) {
  if (!backend) return false;
  const std::string wire_stream = MakeDisplayStreamId(key.slot);
  // The backend's local index can differ from the negotiated stream slot.
  const auto input = std::make_shared<DisplayCapture::Source>();
#ifdef _WIN32
  if (key.separate_cursor) input->cursor_monitor = capture.target->handle;
#endif
  const auto send = [this, key, wire_stream, input](
      unsigned char* data, int size, int width, int height, const char* source,
      const MiniRtcNativeVideoFrame* native) {
#ifdef _WIN32
    if (size == ScreenCapturer::kBackendReset) {
      input->last_frame.store(std::chrono::steady_clock::time_point{});
      return;
    }
#endif
    // A queued frame or idle refresh may outlive its original cover filter.
    if (size <= 0 || !source || input->stream != source || owner_.selected_display_ == key.slot ||
        DisplayWindowCaptureRevision(owner_.privacy_) != key.privacy_revision) return;
#if defined(_WIN32)
    input->last_frame.store(std::chrono::steady_clock::now(), std::memory_order_relaxed);
    if (owner_.DeferDisplayPublication() || !PhysicalDisplayCaptureAvailable()) return;
    if (input->cursor_monitor && input->embedded != current_capture_frame.cursor_embedded) {
      input->embedded = current_capture_frame.cursor_embedded;
      SharedCapturedCursorState().UpdateIndependent(input->embedded, input->cursor_monitor);
    }
#endif
    std::vector<std::string> viewers;
    {
      std::shared_lock lock(owner_.connection_status_mutex_);
      for (const auto& [id, sub] : owner_.controller_display_windows_)
        if (sub.separate_cursor == key.separate_cursor &&
            std::binary_search(sub.slots.begin(), sub.slots.end(), key.slot)) viewers.push_back(id);
    }
    MiniRtcVideoFrame frame{};
    frame.data = reinterpret_cast<const char*>(data);
    frame.size = size;
    frame.width = width;
    frame.height = height;
    frame.native_frame = native;
    for (const auto& id : viewers) {
      if (owner_.UsesHostMirror(id)) continue;
      if (!owner_.DisplayResolutionsReadyForCapture(id) ||
          !owner_.preview_subscriptions_.ShouldSend(id, std::chrono::steady_clock::now(), wire_stream))
        continue;
      owner_.WithController(id, [&](MiniRtcPeerPtr* peer, const std::string& wire) {
        frame.captured_timestamp = MiniRtcGetSystemTimeMicros(peer);
        return PeerSendVideoFrameToPeer(peer, &frame, wire_stream.c_str(), wire.data(), wire.size());
      });
    }
  };
  if (backend->Init(fps, send) == 0) {
    const auto candidates = backend->GetDisplayInfoList();
    const auto match = std::find_if(candidates.begin(), candidates.end(), [&](const DisplayInfo& d) {
      return d.handle == capture.target->handle;
    });
    if (match != candidates.end()) {
      const int index = static_cast<int>(match - candidates.begin());
      input->stream = MakeDisplayStreamId(index);
#ifdef _WIN32
      input->last_frame.store(std::chrono::steady_clock::now());
#endif
      if (backend->SwitchTo(index) == 0 && backend->Start(!key.separate_cursor) == 0) {
#ifdef _WIN32
        const char* method = dynamic_cast<ScreenCapturerDxgi*>(backend.get()) ? "DXGI"
            : dynamic_cast<WgcPluginCapturer*>(backend.get()) ? "WGC" : "GDI";
        LOG_INFO("Independent capture for {}: {} on {}, target {} fps, separate_cursor={}", wire_stream,
                 method, match->name, fps, key.separate_cursor);
#endif
        capture.source = input;
        capture.capturer = std::move(backend);
        return true;
      }
    }
  }
  backend->Destroy();
  return false;
}

}  // namespace crossdesk
