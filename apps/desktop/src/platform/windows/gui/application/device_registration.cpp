#include "device_registration.h"

#include "runtime/gui_runtime.h"

namespace crossdesk {
DeviceRegistration::DeviceRegistration(GuiRuntime& owner) : events_(owner.peer_events_) {
  // CreateConnectionPeer already bound params_.user_data to the handler we retain.
  peer_ = owner.config_center_->CreateIdPeer(&owner.params_, owner.dll_log_path_.c_str(),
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
