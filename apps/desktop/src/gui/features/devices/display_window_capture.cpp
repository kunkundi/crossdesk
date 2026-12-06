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
#include "platform/windows/screen_capturer/screen_capturer_gdi.h"
#elif defined(__APPLE__)
#include "platform/macos/screen_capturer/screen_capturer_sck.h"
#elif defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/screen_capturer/screen_capturer_x11.h"
#endif

namespace crossdesk {
namespace {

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
  std::set<int> requested;
  if (owner_.screen_capturer_is_started_ && !capture_stop_pending_ && !owner_.privacy_.Engaged()) {
    std::shared_lock lock(owner_.connection_status_mutex_);
    for (const auto& id : controllers) {
      const auto it = owner_.controller_display_windows_.find(id);
      if (it != owner_.controller_display_windows_.end())
        requested.insert(it->second.begin(), it->second.end());
    }
    requested.erase(owner_.selected_display_.load());  // Already delivered by the interactive capture.
  }

  if (requested.empty() && display_captures_.empty()) return;
  const auto displays = display_info_list();
  std::erase_if(requested, [&](int slot) {
    return slot < 0 || size_t(slot) >= displays.size() ||
           size_t(slot) >= registered_display_stream_count_.load() ||
           !displays[slot].handle || displays[slot].width <= 0 || displays[slot].height <= 0;
  });
  for (auto it = display_captures_.begin(); it != display_captures_.end();) {
    if (requested.contains(it->first) && it->second.target == displays[it->first]) {
      ++it;
      continue;
    }
    if (it->second.capturer) it->second.capturer->Destroy();
    it = display_captures_.erase(it);
  }

  for (int slot : requested) {
    auto& capture = display_captures_[slot];
    const auto now = std::chrono::steady_clock::now();
    if (capture.capturer || now < capture.retry_at) continue;
    capture.target = displays[slot];
    capture.retry_at = now + std::chrono::seconds(2);
    capture.capturer = StartDisplayWindowCapture(slot, displays[slot]);
  }
}

std::unique_ptr<ScreenCapturer> SessionDeviceManager::StartDisplayWindowCapture(
    int slot, const DisplayInfo& display) {
  auto backend = CreateDisplayCapture();
  if (!backend) return nullptr;
  const std::string wire_stream = MakeDisplayStreamId(slot);
  // Backend enumeration may differ from the stable slots negotiated on connect.
  auto source_stream = std::make_shared<std::string>();
  const auto send = [this, slot, wire_stream, source_stream](
      unsigned char* data, int size, int width, int height, const char* source,
      const MiniRtcNativeVideoFrame* native) {
    if (size <= 0 || !source || *source_stream != source ||
        owner_.selected_display_ == slot || owner_.privacy_.Engaged()) return;
#if defined(_WIN32)
    if (owner_.DeferDisplayPublication() || !IsCurrentSessionUserDesktopActive()) return;
#endif
    std::vector<std::string> viewers;
    {
      std::shared_lock lock(owner_.connection_status_mutex_);
      for (const auto& [id, slots] : owner_.controller_display_windows_)
        if (std::binary_search(slots.begin(), slots.end(), slot)) viewers.push_back(id);
    }
    MiniRtcVideoFrame frame{};
    frame.data = reinterpret_cast<const char*>(data);
    frame.size = size;
    frame.width = width;
    frame.height = height;
    frame.native_frame = native;
    for (const auto& id : viewers) {
      if (owner_.managed_host_frontend_ && id.rfind("lan/", 0) != 0) continue;
      if (!owner_.DisplayResolutionsReadyForCapture(id) ||
          !owner_.preview_subscriptions_.ShouldSend(id, std::chrono::steady_clock::now(), wire_stream))
        continue;
      owner_.WithController(id, [&](MiniRtcPeerPtr* peer, const std::string& wire) {
        frame.captured_timestamp = MiniRtcGetSystemTimeMicros(peer);
        return PeerSendVideoFrameToPeer(peer, &frame, wire_stream.c_str(), wire.data(), wire.size());
      });
    }
  };
  if (backend->Init(30, send) == 0) {
    const auto candidates = backend->GetDisplayInfoList();
    const auto match = std::find_if(candidates.begin(), candidates.end(), [&](const DisplayInfo& d) {
      return d.handle == display.handle;
    });
    if (match != candidates.end()) {
      const int index = static_cast<int>(match - candidates.begin());
      *source_stream = MakeDisplayStreamId(index);
      if (backend->SwitchTo(index) == 0 && backend->Start(true) == 0) {
        return backend;
      }
    }
  }
  backend->Destroy();
  LOG_WARN("Could not start independent capture for {}", wire_stream);
  return nullptr;
}

}  // namespace crossdesk
