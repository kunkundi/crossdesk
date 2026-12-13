#include "device_registration.h"

#include "runtime/gui_runtime.h"

namespace crossdesk {
DeviceRegistration::DeviceRegistration(GuiRuntime& owner, std::shared_ptr<PeerEventHandler> events)
    : events_(std::move(events)) {
  auto params = owner.params_;
  params.user_data = events_.get();
  peer_ = owner.config_center_->CreateIdPeer(&params, owner.dll_log_path_.c_str(),
                                             owner.preferred_video_codec_);
}

DeviceRegistration::~DeviceRegistration() { MiniRtcDestroyPeer(&peer_); }

int DeviceRegistration::Start(const std::string& diagnostics, const std::string& announcements) {
  if (!peer_) return -1;
  if (!diagnostics.empty()) MiniRtcSetDiagnosticDirectory(peer_, diagnostics.c_str());
  if (!announcements.empty()) MiniRtcSetAnnouncementCacheDirectory(peer_, announcements.c_str());
  return MiniRtcInitRegistration(peer_, [](const MiniRtcSessionSignal* signal, void* context) {
    auto& events = *static_cast<PeerEventHandler*>(context);
    auto lease = events.EnterCallback();
    if (!lease || !events.owner_.IdConnectionsAllowed()) return -1;
    return events.owner_.id_router_.Route(*signal) ? 0 : -1;
  });
}

void DeviceRegistration::Close(const std::string& device) {
  if (!device.empty()) MiniRtcLeaveConnection(peer_, device.c_str());
  MiniRtcDestroyPeer(&peer_);
}
}  // namespace crossdesk
