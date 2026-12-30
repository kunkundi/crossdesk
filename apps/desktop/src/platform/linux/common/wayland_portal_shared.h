/*
 * Shared Wayland portal session state used by the Linux Wayland capturer and
 * mouse controller so they can reuse one RemoteDesktop session.
 */

#ifndef _WAYLAND_PORTAL_SHARED_H_
#define _WAYLAND_PORTAL_SHARED_H_

#include <atomic>
#include <cstdint>
#include <string>
#include <optional>

struct DBusConnection;
struct DBusMessageIter;

namespace crossdesk {

struct WaylandPortalStream {
  uint32_t id = 0;
  int width = 0;
  int height = 0;
  double absolute_scale = 1.0;
  bool legacy_coordinates = false;
};

struct SharedWaylandPortalSessionInfo {
  DBusConnection* connection = nullptr;
  std::string session_handle;
  WaylandPortalStream stream;
  bool pointer_granted = false;
  bool touch_granted = false;
};

#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
WaylandPortalStream ReadWaylandPortalStream(DBusConnection* connection,
                                            const std::string& session,
                                            DBusMessageIter* streams);

class WaylandPortalClosedWatch {
 public:
  WaylandPortalClosedWatch(DBusConnection* connection, const std::string& session);
  ~WaylandPortalClosedWatch();
  bool Poll(int timeout_ms = 0);

 private:
  DBusConnection* connection_;
  std::string match_rule_;
  std::string session_;
  std::atomic<bool> closed_{false};
  struct Filter;
};
#endif

std::optional<uint32_t> AvailableWaylandDeviceTypes(DBusConnection* connection);
bool SupportsPortalPersistence(DBusConnection* connection);
uint32_t WaylandPointerDeviceTypes(DBusConnection* connection);
WaylandPortalStream SharedWaylandStream(uint32_t id);
void UpdateSharedWaylandScale(uint32_t id, int width, int height, double scale);
bool PublishSharedWaylandPortalSession(
    const SharedWaylandPortalSessionInfo& info);
bool AcquireSharedWaylandPortalSession(bool require_pointer,
                                       SharedWaylandPortalSessionInfo* out);
bool ReleaseSharedWaylandPortalSession(DBusConnection** connection_out,
                                       std::string* session_handle_out);
void CloseWaylandPortalSessionAndConnection(DBusConnection* connection,
                                            const std::string& session_handle,
                                            const char* close_action);

}  // namespace crossdesk

#endif
