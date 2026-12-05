#include "wayland_portal_shared.h"

#include <chrono>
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
    LOG_ERROR("{} failed: {} ({})", action,
              error->message ? error->message : "unknown",
              error->name ? error->name : "unknown");
  } else {
    LOG_ERROR("{} failed", action);
  }
}

#endif
}  // namespace

#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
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

uint32_t WaylandPointerDeviceTypes(DBusConnection* connection) {
  uint32_t devices = 2;  // Preserve pointer-only requests on older portals.
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
  auto* request = dbus_message_new_method_call(kPortalBusName, "/org/freedesktop/portal/desktop",
      "org.freedesktop.DBus.Properties", "Get");
  if (!request) return devices;
  const char* interface = "org.freedesktop.portal.RemoteDesktop";
  const char* name = "AvailableDeviceTypes";
  dbus_message_append_args(request, DBUS_TYPE_STRING, &interface, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID);
  auto* reply = dbus_connection_send_with_reply_and_block(connection, request, 1000, nullptr);
  dbus_message_unref(request);
  if (reply) {
    DBusMessageIter iter{}, value{};
    if (dbus_message_iter_init(reply, &iter) && dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_VARIANT) {
      dbus_message_iter_recurse(&iter, &value);
      if (dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_UINT32) {
        uint32_t available = 0;
        dbus_message_iter_get_basic(&value, &available);
        devices |= available & 4u;  // TOUCHSCREEN
      }
    }
    dbus_message_unref(reply);
  }
#endif
  return devices;
}

bool PublishSharedWaylandPortalSession(
    const SharedWaylandPortalSessionInfo& info) {
  if (!info.connection || info.session_handle.empty() || info.stream_id == 0) {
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
        dbus_message_unref(reply);
      }
      dbus_message_unref(message);
    }

    if (!closed.Poll(kPortalCloseWaitMs))
      LOG_WARN("Timed out waiting for portal session to close: {}", session_handle);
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
