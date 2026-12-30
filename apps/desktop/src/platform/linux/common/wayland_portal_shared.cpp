#include "wayland_portal_shared.h"

#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>

#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
#include <dbus/dbus.h>
#endif

#include "rd_log.h"

namespace crossdesk {

namespace {

std::mutex& SharedSessionMutex() {
  static std::mutex mutex;
  return mutex;
}

SharedWaylandPortalSessionInfo& SharedSessionInfo() {
  static SharedWaylandPortalSessionInfo info;
  return info;
}

bool& SharedSessionActive() {
  static bool active = false;
  return active;
}

int& SharedSessionRefs() {
  static int refs = 0;
  return refs;
}

#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
constexpr const char* kPortalBusName = "org.freedesktop.portal.Desktop";
constexpr const char* kPortalSessionInterface =
    "org.freedesktop.portal.Session";
constexpr int kPortalCloseWaitMs = 100;

void LogCloseDbusError(const char* action, DBusError* error) {
  if (error && dbus_error_is_set(error)) {
    LOG_ERROR("{} failed: {}", action,
              error->name ? error->name : "unknown");
  } else {
    LOG_ERROR("{} failed", action);
  }
}

bool ReadStreamInteger(DBusMessageIter* iter, int* value) {
  const int type = dbus_message_iter_get_arg_type(iter);
  if (type != DBUS_TYPE_INT32 && type != DBUS_TYPE_UINT32) return false;
  dbus_message_iter_get_basic(iter, value);
  return true;
}

// The portal forwards absolute coordinates to Mutter in stream pixels. Its
// published monitor position and bounds, however, come from the logical layout.
double MutterAbsoluteScale(DBusConnection* connection,
                           const std::string& session, int x, int y) {
  using Message = std::unique_ptr<DBusMessage, decltype(&dbus_message_unref)>;
  // A Mutter desktop can also run other portal implementations. Only apply
  // its legacy coordinate conversion to a session exported by the GNOME
  // backend.
  Message probe(dbus_message_new_method_call(
                    "org.freedesktop.impl.portal.desktop.gnome",
                    session.c_str(), DBUS_INTERFACE_PROPERTIES, "Get"),
                dbus_message_unref);
  if (!probe) return 1.0;
  dbus_message_set_auto_start(probe.get(), false);
  const char* interface = "org.freedesktop.impl.portal.Session";
  const char* property = "version";
  dbus_message_append_args(probe.get(), DBUS_TYPE_STRING, &interface,
                           DBUS_TYPE_STRING, &property, DBUS_TYPE_INVALID);
  Message version(dbus_connection_send_with_reply_and_block(
                      connection, probe.get(), 1000, nullptr),
                  dbus_message_unref);
  if (!version || !dbus_message_has_signature(version.get(), "v")) return 1.0;

  constexpr char service[] = "org.gnome.Mutter.DisplayConfig";
  Message request(
      dbus_message_new_method_call(service, "/org/gnome/Mutter/DisplayConfig",
                                   service, "GetCurrentState"),
      dbus_message_unref);
  if (!request) return 1.0;
  dbus_message_set_auto_start(request.get(), false);
  Message reply(dbus_connection_send_with_reply_and_block(
                    connection, request.get(), 1000, nullptr),
                dbus_message_unref);
  if (!reply || !dbus_message_has_signature(
                    reply.get(),
                    "ua((ssss)a(siiddada{sv})a{sv})a(iiduba(ssss)a{sv})a{sv}"))
    return 1.0;

  DBusMessageIter args, monitors, props;
  dbus_message_iter_init(reply.get(), &args);
  dbus_message_iter_next(&args);  // Skip the serial and physical monitor list.
  dbus_message_iter_next(&args);
  dbus_message_iter_recurse(&args, &monitors);
  dbus_message_iter_next(&args);
  dbus_message_iter_recurse(&args, &props);
  while (dbus_message_iter_get_arg_type(&props) == DBUS_TYPE_DICT_ENTRY) {
    DBusMessageIter entry, value;
    const char* key = nullptr;
    dbus_message_iter_recurse(&props, &entry);
    dbus_message_iter_get_basic(&entry, &key);
    if (std::strcmp(key, "layout-mode") == 0) {
      dbus_message_iter_next(&entry);
      dbus_message_iter_recurse(&entry, &value);
      uint32_t mode = 0;
      if (dbus_message_iter_get_arg_type(&value) != DBUS_TYPE_UINT32)
        return 1.0;
      dbus_message_iter_get_basic(&value, &mode);
      if (mode != 1)
        return 1.0;  // Physical layout uses unscaled absolute motion.
      break;
    }
    dbus_message_iter_next(&props);
  }
  while (dbus_message_iter_get_arg_type(&monitors) == DBUS_TYPE_STRUCT) {
    DBusMessageIter monitor;
    dbus_message_iter_recurse(&monitors, &monitor);
    int32_t left, top;
    dbus_message_iter_get_basic(&monitor, &left);
    dbus_message_iter_next(&monitor);
    dbus_message_iter_get_basic(&monitor, &top);
    if (left == x && top == y) {
      double scale;
      dbus_message_iter_next(&monitor);
      dbus_message_iter_get_basic(&monitor, &scale);
      return std::isfinite(scale) && scale > 0 ? scale : 1.0;
    }
    dbus_message_iter_next(&monitors);
  }
  return 1.0;
}

#endif
}  // namespace

#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
WaylandPortalStream ReadWaylandPortalStream(DBusConnection* connection,
                                            const std::string& session,
                                            DBusMessageIter* streams) {
  WaylandPortalStream result;
  DBusMessageIter items, stream, props;
  if (dbus_message_iter_get_arg_type(streams) != DBUS_TYPE_ARRAY) return result;
  dbus_message_iter_recurse(streams, &items);
  if (dbus_message_iter_get_arg_type(&items) != DBUS_TYPE_STRUCT) return result;
  dbus_message_iter_recurse(&items, &stream);
  if (dbus_message_iter_get_arg_type(&stream) != DBUS_TYPE_UINT32)
    return result;
  dbus_message_iter_get_basic(&stream, &result.id);
  if (!dbus_message_iter_next(&stream) ||
      dbus_message_iter_get_arg_type(&stream) != DBUS_TYPE_ARRAY)
    return result;
  dbus_message_iter_recurse(&stream, &props);

  int logical_width = 0, logical_height = 0;
  int x = 0, y = 0;
  bool has_position = false;
  while (dbus_message_iter_get_arg_type(&props) == DBUS_TYPE_DICT_ENTRY) {
    DBusMessageIter entry, value, pair;
    const char* key = nullptr;
    dbus_message_iter_recurse(&props, &entry);
    if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING) break;
    dbus_message_iter_get_basic(&entry, &key);
    if (!dbus_message_iter_next(&entry) ||
        dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT)
      break;
    dbus_message_iter_recurse(&entry, &value);
    if (dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_STRUCT) {
      dbus_message_iter_recurse(&value, &pair);
      int first, second;
      if (ReadStreamInteger(&pair, &first) && dbus_message_iter_next(&pair) &&
          ReadStreamInteger(&pair, &second)) {
        if (std::strcmp(key, "position") == 0) {
          x = first;
          y = second;
          has_position = true;
        } else if (std::strcmp(key, "logical_size") == 0) {
          logical_width = first;
          logical_height = second;
        } else if (std::strcmp(key, "size") == 0) {
          result.width = first;
          result.height = second;
        }
      }
    }
    dbus_message_iter_next(&props);
  }
  if (logical_width > 0 && logical_height > 0) {
    result.width = logical_width;
    result.height = logical_height;
  } else if (has_position && result.width > 0 && result.height > 0) {
    result.legacy_coordinates = true;
    result.absolute_scale = MutterAbsoluteScale(connection, session, x, y);
  }
  return result;
}

struct WaylandPortalClosedWatch::Filter {
  static DBusHandlerResult OnSignal(DBusConnection*, DBusMessage* message, void* data) {
    auto& watch = *static_cast<WaylandPortalClosedWatch*>(data);
    if (dbus_message_is_signal(message, kPortalSessionInterface, "Closed") &&
        dbus_message_has_path(message, watch.session_.c_str())) {
      watch.closed_ = true;
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  }
};

WaylandPortalClosedWatch::WaylandPortalClosedWatch(DBusConnection* connection,
                                                   const std::string& session)
    : connection_(connection), session_(session) {
  const auto rule = "type='signal',sender='org.freedesktop.portal.Desktop',"
                    "interface='org.freedesktop.portal.Session',member='Closed',path='" + session + "'";
  DBusError error = DBUS_ERROR_INIT;
  dbus_bus_add_match(connection_, rule.c_str(), &error);
  if (dbus_error_is_set(&error)) {
    LogCloseDbusError("dbus_bus_add_match(Session.Closed)", &error);
    dbus_error_free(&error);
    return;
  }
  match_rule_ = rule;
  if (!dbus_connection_add_filter(connection_, Filter::OnSignal, this, nullptr)) {
    dbus_bus_remove_match(connection_, rule.c_str(), nullptr);
    match_rule_.clear();
  }
}

WaylandPortalClosedWatch::~WaylandPortalClosedWatch() {
  if (match_rule_.empty()) return;
  dbus_connection_remove_filter(connection_, Filter::OnSignal, this);
  dbus_bus_remove_match(connection_, match_rule_.c_str(), nullptr);
}

bool WaylandPortalClosedWatch::Poll(int timeout_ms) {
  if (match_rule_.empty() || closed_) return true;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  do {
    if (!dbus_connection_read_write(connection_, timeout_ms)) return true;
    while (dbus_connection_dispatch(connection_) == DBUS_DISPATCH_DATA_REMAINS) {}
    if (closed_) return true;
    timeout_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now()).count());
  } while (timeout_ms > 0);
  return false;
}
#endif

namespace {
constexpr char kRemoteDesktop[] = "org.freedesktop.portal.RemoteDesktop";
constexpr char kScreenCast[] = "org.freedesktop.portal.ScreenCast";

std::optional<uint32_t> PortalProperty(DBusConnection* connection,
                                       const char* interface, const char* name,
                                       bool* missing = nullptr) {
  std::optional<uint32_t> result;
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
  auto* request = dbus_message_new_method_call(kPortalBusName, "/org/freedesktop/portal/desktop",
      "org.freedesktop.DBus.Properties", "Get");
  if (!request) return result;
  dbus_message_append_args(request, DBUS_TYPE_STRING, &interface, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID);
  DBusError error = DBUS_ERROR_INIT;
  auto* reply = dbus_connection_send_with_reply_and_block(connection, request, 1000, &error);
  dbus_message_unref(request);
  // GDBus uses InvalidArgs for "no such interface" and for "no such
  // property". Check both original RemoteDesktop properties before deciding.
  if (missing)
    *missing = dbus_error_has_name(&error, DBUS_ERROR_UNKNOWN_INTERFACE) ||
               dbus_error_has_name(&error, DBUS_ERROR_INVALID_ARGS);
  dbus_error_free(&error);
  if (reply) {
    DBusMessageIter iter{}, value{};
    if (dbus_message_iter_init(reply, &iter) && dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_VARIANT) {
      dbus_message_iter_recurse(&iter, &value);
      if (dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_UINT32) {
        uint32_t number = 0;
        dbus_message_iter_get_basic(&value, &number);
        result = number;
      }
    }
    dbus_message_unref(reply);
  }
#endif
  return result;
}
}  // namespace

std::optional<uint32_t> AvailableWaylandDeviceTypes(DBusConnection* connection) {
  return PortalProperty(connection, kRemoteDesktop, "AvailableDeviceTypes");
}

std::optional<uint32_t> AvailableWaylandSourceTypes(DBusConnection* connection) {
  return PortalProperty(connection, kScreenCast, "AvailableSourceTypes");
}

std::optional<uint32_t> AvailableWaylandCursorModes(DBusConnection* connection) {
  return PortalProperty(connection, kScreenCast, "AvailableCursorModes");
}

WaylandPortalCapabilities QueryWaylandPortals(DBusConnection* connection) {
  WaylandPortalCapabilities result;
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
  auto* bus = connection ? connection : dbus_bus_get(DBUS_BUS_SESSION, nullptr);
  if (!bus) return result;
  result.screen_cast = PortalProperty(bus, kScreenCast, "version").value_or(0);
  bool missing_version = false, missing_devices = false;
  result.remote_desktop = PortalProperty(bus, kRemoteDesktop, "version",
                                         &missing_version).value_or(0);
  result.devices = PortalProperty(bus, kRemoteDesktop, "AvailableDeviceTypes", &missing_devices);
  result.remote_missing = result.screen_cast && missing_version && missing_devices;
  if (!connection) dbus_connection_unref(bus);
#endif
  return result;
}

bool SharedWaylandPointerGranted() {
  std::lock_guard lock(SharedSessionMutex());
  return SharedSessionActive() && SharedSessionInfo().pointer_granted;
}

std::string SharedWaylandPointerSession() {
  std::lock_guard lock(SharedSessionMutex());
  if (!SharedSessionActive() || !SharedSessionInfo().pointer_granted) return {};
  return SharedSessionInfo().session_handle;
}

WaylandPortalStream SharedWaylandStream(uint32_t id) {
  std::lock_guard lock(SharedSessionMutex());
  const auto& stream = SharedSessionInfo().stream;
  return SharedSessionActive() && stream.id == id ? stream : WaylandPortalStream{};
}

void UpdateSharedWaylandScale(uint32_t id, int width, int height, double scale) {
  std::lock_guard lock(SharedSessionMutex());
  auto& stream = SharedSessionInfo().stream;
  if (!SharedSessionActive() || stream.id != id) return;
  stream.width = width;
  stream.height = height;
  stream.absolute_scale = stream.legacy_coordinates ? scale : 1.0;
}

bool PublishSharedWaylandPortalSession(
    const SharedWaylandPortalSessionInfo& info) {
  if (!info.connection || info.session_handle.empty() || info.stream.id == 0) {
    return false;
  }

  std::lock_guard<std::mutex> lock(SharedSessionMutex());
  if (SharedSessionActive()) {
    const auto& active_info = SharedSessionInfo();
    if (active_info.session_handle != info.session_handle &&
        SharedSessionRefs() > 0) {
      return false;
    }
  }

  const bool same_session =
      SharedSessionActive() &&
      SharedSessionInfo().session_handle == info.session_handle;
  SharedSessionInfo() = info;
  SharedSessionActive() = true;
  if (!same_session || SharedSessionRefs() <= 0) {
    SharedSessionRefs() = 1;
  }
  return true;
}

bool AcquireSharedWaylandPortalSession(bool require_pointer,
                                       SharedWaylandPortalSessionInfo* out) {
  if (!out) {
    return false;
  }

  std::lock_guard<std::mutex> lock(SharedSessionMutex());
  if (!SharedSessionActive()) {
    return false;
  }

  const auto& info = SharedSessionInfo();
  if (require_pointer && !info.pointer_granted) {
    return false;
  }

  ++SharedSessionRefs();
  *out = info;
  return true;
}

bool ReleaseSharedWaylandPortalSession(DBusConnection** connection_out,
                                       std::string* session_handle_out) {
  if (connection_out) {
    *connection_out = nullptr;
  }
  if (session_handle_out) {
    session_handle_out->clear();
  }

  std::lock_guard<std::mutex> lock(SharedSessionMutex());
  if (!SharedSessionActive()) {
    return false;
  }

  if (SharedSessionRefs() > 0) {
    --SharedSessionRefs();
  }

  if (SharedSessionRefs() > 0) {
    return true;
  }

  if (connection_out) {
    *connection_out = SharedSessionInfo().connection;
  }
  if (session_handle_out) {
    *session_handle_out = SharedSessionInfo().session_handle;
  }

  SharedSessionInfo() = SharedWaylandPortalSessionInfo{};
  SharedSessionActive() = false;
  SharedSessionRefs() = 0;
  return true;
}

void CloseWaylandPortalSessionAndConnection(DBusConnection* connection,
                                            const std::string& session_handle,
                                            const char* close_action) {
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
  if (!connection) {
    return;
  }

  if (!session_handle.empty()) {
    WaylandPortalClosedWatch closed(connection, session_handle);
    bool acknowledged = false;
    DBusMessage* message = dbus_message_new_method_call(
        kPortalBusName, session_handle.c_str(), kPortalSessionInterface,
        "Close");
    if (message) {
      DBusError error;
      dbus_error_init(&error);
      DBusMessage* reply = dbus_connection_send_with_reply_and_block(
          connection, message, 1000, &error);
      if (!reply && dbus_error_is_set(&error)) {
        LogCloseDbusError(close_action, &error);
        dbus_error_free(&error);
      }
      if (reply) {
        acknowledged = true;
        dbus_message_unref(reply);
      }
      dbus_message_unref(message);
    }

    // Some portals only emit Closed when the desktop ends the session.
    // A successful reply to our own Close already confirms the teardown.
    if (!acknowledged && !closed.Poll(kPortalCloseWaitMs))
      LOG_WARN("Timed out waiting for portal session to close");
  }

  dbus_connection_close(connection);
  dbus_connection_unref(connection);
#else
  (void)connection;
  (void)session_handle;
  (void)close_action;
#endif
}

}  // namespace crossdesk
