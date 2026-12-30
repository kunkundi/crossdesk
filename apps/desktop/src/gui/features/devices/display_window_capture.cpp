#include "features/devices/session_device_manager.h"

#include <algorithm>
#include <map>

#include <display_stream_id.h>
#include "platform.h"
#include "rd_log.h"
#include "runtime/gui_runtime.h"
#include "screen_capturer.h"

#if defined(_WIN32)
#include "interactive_desktop.h"
#include "platform/windows/privacy/privacy_display_off.h"
#include "platform/windows/screen_capturer/captured_cursor_state.h"
#include "platform/windows/screen_capturer/display_label.h"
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

// The primary backend follows the isolated desktop. During isolation
// the only other source eligible for capture is the session's extension.
bool IndependentCaptureAvailable(bool extension) {
#ifdef _WIN32
  const auto output = GetWindowsPrivacyOutputState();
  return IsCurrentSessionUserDesktopActive() &&
         (output == PrivacyOutputState::inactive ||
          (output == PrivacyOutputState::isolated && extension));
#elif defined(__APPLE__)
  return extension || !GetMacPrivacyCaptureState().IsolatedTarget();
#else
  return true;
#endif
}

std::unique_ptr<ScreenCapturer> CreateDisplayCapture() {
#if defined(_WIN32)
  return std::make_unique<ScreenCapturerGdi>();
#elif defined(__APPLE__)
  return std::make_unique<ScreenCapturerSck>();
#elif defined(__linux__) && !defined(__OHOS__)
  auto capture = std::make_unique<ScreenCapturerX11>();
  capture->RequireOutput();
  return capture;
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
  return !owner_.greeter_ && !IsWaylandSession();
#elif defined(_WIN32) || defined(__APPLE__)
  return true;
#else
  return false;
#endif
}

std::vector<std::string> SessionDeviceManager::DisplayViewers(
    int slot, std::optional<bool> separate_cursor) const {
  std::vector<std::string> viewers;
#ifdef __APPLE__
  const auto binding = CaptureBinding(slot);
  if (!binding.binding) return viewers;
  const bool legacy = binding.stream_id == MakeDisplayStreamId(slot);
#endif
  std::shared_lock lock(owner_.connection_status_mutex_);
  for (const auto& [id, sub] : owner_.controller_displays_) {
    if (!sub.Wants(slot)) continue;
#ifdef __APPLE__
    if (sub.view.revision ? !sub.view.Matches(slot, binding) : !legacy) continue;
#endif
    // The primary backend handles cursor presentation itself. Independent
    // captures have distinct versions with and without an embedded cursor.
    if (separate_cursor && *separate_cursor != sub.SeparateCursor(slot)) continue;
    viewers.push_back(id);
  }
  return viewers;
}

bool SessionDeviceManager::PrepareIndependentDisplay(int slot, bool separate_cursor) {
  const auto revision = DisplayWindowCaptureRevision(owner_.privacy_);
  if (!SupportsDisplayWindows() || !revision) return false;
#ifdef _WIN32
  if (owner_.DeferDisplayPublication()) return false;
#endif
  if (!IndependentCaptureAvailable(slot == ExtendedDisplaySlot())) return false;
  const auto displays = display_info_list();
  if (size_t(slot) >= displays.size() || !displays[slot].handle ||
      displays[slot].width <= 0 || displays[slot].height <= 0) return false;
  const DisplayCaptureKey key{slot, separate_cursor, *revision};
  auto& capture = display_captures_[key];
  if (capture.capturer && capture.target == displays[slot]) return true;
  capture = {};
  capture.target = displays[slot];
  const bool prefer_dxgi = separate_cursor || !display_captures_.contains({slot, true, *revision});
  if (StartIndependentCapture(key, capture, prefer_dxgi, capture_frame_rate_.load())) return true;
  display_captures_.erase(key);
  return false;
}

void SessionDeviceManager::UpdateDisplayCaptures() {
  // The input thread can be resetting the display against a draining backend.
  // Retry next frame instead of blocking the UI and LAN session pump.
  std::unique_lock captures_lock(display_captures_mutex_, std::try_to_lock);
  if (!captures_lock) return;
  // A main view and a detached window can share the same capture. Keep the
  // interactive frame rate whenever a main view uses it.
  std::map<DisplayCaptureKey, bool> requested;
  bool primary_needed = false;
  const auto revision = DisplayWindowCaptureRevision(owner_.privacy_);
  if (owner_.screen_capturer_is_started_ && !capture_stop_pending_ && revision) {
    const int primary = owner_.selected_display_.load();
    std::shared_lock lock(owner_.connection_status_mutex_);
    for (const auto& [id, sub] : owner_.controller_displays_) {
      if (owner_.UsesHostMirror(id)) continue;
#ifdef __APPLE__
      if (const auto slot = sub.selection.target; slot >= 0) {
        if (slot == primary) primary_needed = true;
        else requested[{slot, sub.separate_main_cursor, *revision}] = true;
      }
#endif
      if (sub.Wants(primary)) primary_needed = true;
      if (sub.main_slot >= 0 && sub.main_slot != primary)
        requested[{sub.main_slot, sub.separate_main_cursor, *revision}] = true;
      for (int slot : sub.windows)
        if (slot != primary && slot != sub.main_slot)
          requested.try_emplace(DisplayCaptureKey{slot, sub.separate_window_cursor, *revision}, false);
    }
  }

  if (requested.empty() && display_captures_.empty()) return;
#ifdef _WIN32
  if (!requested.empty() && owner_.DeferDisplayPublication())
    requested.clear();
#endif
  const auto displays = display_info_list();
  std::erase_if(requested, [&](const auto& request) {
    const int slot = request.first.slot;
    const bool extended = slot == ExtendedDisplaySlot();
    return slot < 0 || size_t(slot) >= displays.size() || !IndependentCaptureAvailable(extended) ||
#ifdef __APPLE__
           !displays[slot].stream.binding ||
#else
           (size_t(slot) >= DisplayStreamCount() && !extended) ||
#endif
           !displays[slot].handle || displays[slot].width <= 0 || displays[slot].height <= 0;
  });
  // The last viewer of the primary output may have disconnected or closed
  // its detached window. Retire the unused feed without changing any view.
  const auto now = std::chrono::steady_clock::now();
  if (!primary_needed && now >= next_primary_retry_) {
    // The extra stream has no slot in the original backend. Its independent
    // capturer stays live even when it is the only main view.
    const auto main = std::find_if(requested.begin(), requested.end(), [&](const auto& entry) {
      return entry.second && entry.first.slot != ExtendedDisplaySlot();
    });
    if (main != requested.end()) {
      const int slot = main->first.slot;
      if (SwitchPrimaryDisplay(slot) == 0)
        std::erase_if(requested, [slot](const auto& entry) { return entry.first.slot == slot; });
      else
        next_primary_retry_ = now + std::chrono::seconds(2);
    }
  }
  // DuplicateOutput allows one owner per process/output. Give the native
  // stream that duplication when a Web viewer also requests this display.
  const auto prefer_dxgi = [&](DisplayCaptureKey key) {
    return key.separate_cursor || !requested.contains({key.slot, true, key.privacy_revision});
  };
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

  for (const auto& [key, main_view] : requested) {
    const int slot = key.slot;
    auto& capture = display_captures_[key];
#ifdef _WIN32
    const int fps = capture_frame_rate_.load();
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
#else
    const int fps = main_view ? capture_frame_rate_.load() : 30;
    if (capture.capturer) {
      capture.capturer->SetCaptureFrameRate(fps);
      capture.capturer->SetConstantFrameRate(
          main_view && owner_.preview_subscriptions_.WantsConstantFrameRate(
                           owner_.ConnectedControllers()));
    }
#endif
    if (capture.capturer || now < capture.retry_at) continue;
    capture.target = displays[slot];
    capture.retry_at = now + std::chrono::seconds(2);
    if (!StartIndependentCapture(key, capture, prefer_dxgi(key), fps))
      LOG_WARN("Could not start independent capture for {}", MakeDisplayStreamId(slot));
  }
}

bool SessionDeviceManager::StartIndependentCapture(
    DisplayCaptureKey key, DisplayCapture& capture, [[maybe_unused]] bool prefer_dxgi, int fps) {
#ifdef _WIN32
  capture.prefer_dxgi = prefer_dxgi;
  if (prefer_dxgi && StartDisplayWindowCapture(
          key, capture, std::make_unique<ScreenCapturerDxgi>(&capture_frame_rate_), fps)) return true;
  if (StartDisplayWindowCapture(key, capture, WgcPluginCapturer::Create(&capture_frame_rate_), fps))
    return true;
  LOG_WARN("Independent capture falling back to GDI on {}", MakeDisplayStreamId(key.slot));
  return StartDisplayWindowCapture(key, capture, CreateDisplayCapture(), 30);
#else
  return StartDisplayWindowCapture(key, capture, CreateDisplayCapture(), fps);
#endif
}

bool SessionDeviceManager::StartDisplayWindowCapture(
    DisplayCaptureKey key, DisplayCapture& capture, std::unique_ptr<ScreenCapturer> backend, int fps) {
  if (!backend) return false;
#ifdef __APPLE__
  const auto binding = capture.target->stream;
  if (!binding.binding) return false;
#else
  const RemoteDisplayBinding binding{1, MakeDisplayStreamId(key.slot)};
#endif
  // The backend's local index can differ from the negotiated stream slot.
  const auto input = std::make_shared<DisplayCapture::Source>();
#ifdef _WIN32
  if (key.separate_cursor) input->cursor_monitor = capture.target->handle;
#endif
  const bool extension = key.slot == ExtendedDisplaySlot();
#ifdef _WIN32
  if (extension) {
    const auto device = FindExtendedVddDeviceName();
    if (device.empty() || GetDisplayLabel(device) != capture.target->name) return false;
  }
#endif
  const auto send = [this, key, binding, input, extension](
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
        DisplayWindowCaptureRevision(owner_.privacy_) != key.privacy_revision ||
        !IndependentCaptureAvailable(extension)) return;
#if defined(_WIN32)
    input->last_frame.store(std::chrono::steady_clock::now(), std::memory_order_relaxed);
    if (owner_.DeferDisplayPublication()) return;
    if (input->cursor_monitor && input->embedded != current_capture_frame.cursor_embedded) {
      input->embedded = current_capture_frame.cursor_embedded;
      SharedCapturedCursorState().UpdateIndependent(input->embedded, input->cursor_monitor);
    }
#endif
    const auto& wire_stream = binding.stream_id;
    MiniRtcVideoFrame frame{};
    frame.data = reinterpret_cast<const char*>(data);
    frame.size = size;
    frame.width = width;
    frame.height = height;
    frame.native_frame = native;
#ifdef __APPLE__
    if (CaptureBinding(key.slot) != binding) return;
    owner_.UpdateDisplaySelections(key.slot, wire_stream);
#endif
    for (const auto& id : DisplayViewers(key.slot, key.separate_cursor)) {
      if (owner_.UsesHostMirror(id)) continue;
      if (!owner_.DisplayResolutionsReadyForCapture(id) ||
          !owner_.preview_subscriptions_.ShouldSend(id, std::chrono::steady_clock::now(), wire_stream))
        continue;
#ifndef __OHOS__
      owner_.OfferCaretFrame(id, key.slot, frame);
#endif
      owner_.WithController(id, [&](MiniRtcPeerPtr* peer, const std::string& wire) {
        frame.captured_timestamp = MiniRtcGetSystemTimeMicros(peer);
        return PeerSendVideoFrameToPeer(peer, &frame, wire_stream.c_str(), wire.data(), wire.size());
      });
    }
  };
  if (backend->Init(fps, send) == 0) {
    const auto candidates = backend->GetDisplayInfoList();
    const auto match = std::find_if(candidates.begin(), candidates.end(), [&](const DisplayInfo& d) {
#ifdef _WIN32
      if (extension && d.name != capture.target->name) return false;
#endif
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
        LOG_INFO("Independent capture for {}: {} on {}, target {} fps, separate_cursor={}", binding.stream_id,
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
