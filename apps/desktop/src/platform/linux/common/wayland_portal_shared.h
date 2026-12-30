/*
 * Shared Wayland portal session state used by the Linux Wayland capturer and
 * mouse controller so they can reuse one RemoteDesktop session.
 */

#ifndef _WAYLAND_PORTAL_SHARED_H_
#define _WAYLAND_PORTAL_SHARED_H_

#include <atomic>
#include <cstdint>
#include <optional>
#include <string>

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

// The two portal interfaces are versioned independently. An old or unknown
// version still supports the original consent flow, without restore options.
struct WaylandPortalCapabilities {
  uint32_t remote_desktop = 0;
  uint32_t screen_cast = 0;
  std::optional<uint32_t> devices;
  bool remote_missing = false;

  bool ScreenOnly() const { return remote_missing || (devices && !(*devices & 2u)); }
  bool CanRememberScreen() const { return ScreenOnly() ? screen_cast >= 4 : remote_desktop >= 2; }
  bool CanRememberKeyboard() const {
    return !ScreenOnly() && remote_desktop >= 2 && (!devices || (*devices & 1u));
  }
  uint32_t PointerDevices() const { return 2u | (devices.value_or(0) & 4u); }
};

WaylandPortalCapabilities QueryWaylandPortals(DBusConnection* connection);
std::optional<uint32_t> AvailableWaylandSourceTypes(DBusConnection* connection);
std::optional<uint32_t> AvailableWaylandCursorModes(DBusConnection* connection);
std::optional<uint32_t> AvailableWaylandDeviceTypes(DBusConnection* connection);
bool SharedWaylandPointerGranted();
std::string SharedWaylandPointerSession();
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
