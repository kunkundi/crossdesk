#include <algorithm>
#include <array>

#include <remote_action.h>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "mouse_controller.h"

#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
#include <dbus/dbus.h>
#include <linux/input-event-codes.h>
#endif

#include "platform.h"
#include "rd_log.h"
#include "wayland_portal_consent.h"
#include "wayland_portal_shared.h"

namespace crossdesk {

void PlatformMouseController::OnWaylandDisplayInfoListUpdated() {
  const uintptr_t stream0 =
      display_info_list_.empty()
          ? 0
          : reinterpret_cast<uintptr_t>(display_info_list_[0].handle);
  const int width0 =
      display_info_list_.empty() ? 0 : display_info_list_[0].width;
  const int height0 =
      display_info_list_.empty() ? 0 : display_info_list_[0].height;
  const bool should_log = !logged_wayland_display_info_ ||
                          stream0 != last_logged_wayland_stream_ ||
                          width0 != last_logged_wayland_width_ ||
                          height0 != last_logged_wayland_height_;

  if (!should_log) {
    return;
  }

  if (using_shared_wayland_session_ && stream0 == wayland_absolute_stream_id_) {
    const auto stream = SharedWaylandStream(wayland_absolute_stream_id_);
    if (stream.id) {
      wayland_portal_space_width_ = stream.width;
      wayland_portal_space_height_ = stream.height;
      wayland_absolute_scale_ = stream.absolute_scale;
    }
  }
  last_display_index_ = -1;
  logged_wayland_display_info_ = true;
  last_logged_wayland_stream_ = stream0;
  last_logged_wayland_width_ = width0;
  last_logged_wayland_height_ = height0;

  for (size_t i = 0; i < display_info_list_.size(); ++i) {
    const auto& display = display_info_list_[i];
    LOG_INFO(
        "Wayland mouse display info [{}]: name={}, rect=({},{})->({},{}) "
        "size={}x{}, stream={}",
        i, display.name, display.left, display.top, display.right,
        display.bottom, display.width, display.height,
        reinterpret_cast<uintptr_t>(display.handle));
  }
}

#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
namespace {

constexpr const char* kPortalBusName = "org.freedesktop.portal.Desktop";
constexpr const char* kPortalObjectPath = "/org/freedesktop/portal/desktop";
constexpr const char* kPortalRemoteDesktopInterface =
    "org.freedesktop.portal.RemoteDesktop";
constexpr const char* kPortalScreenCastInterface =
    "org.freedesktop.portal.ScreenCast";
constexpr const char* kPortalRequestInterface =
    "org.freedesktop.portal.Request";
constexpr const char* kPortalSessionInterface =
    "org.freedesktop.portal.Session";
constexpr const char* kPortalRequestPathPrefix =
    "/org/freedesktop/portal/desktop/request/";
constexpr const char* kPortalSessionPathPrefix =
    "/org/freedesktop/portal/desktop/session/";

constexpr uint32_t kRemoteDesktopDevicePointer = 2u;
constexpr uint32_t kScreenCastSourceMonitor = 1u;

constexpr uint32_t kPointerReleased = 0u;
constexpr uint32_t kPointerPressed = 1u;

constexpr uint32_t kPointerAxisVertical = 0u;
constexpr uint32_t kPointerAxisHorizontal = 1u;
constexpr int32_t kKdePortalWheelUnitsPerNotch = 15;

bool IsKdeWaylandSession() {
  static const bool is_kde = [] {
    if (const char* full = std::getenv("KDE_FULL_SESSION");
        full && full[0] != '\0') {
      return true;
    }
    const char* desktop = std::getenv("XDG_CURRENT_DESKTOP");
    if (!desktop || desktop[0] == '\0') return false;
    return std::strstr(desktop, "KDE") != nullptr;
  }();
  return is_kde;
}

int32_t ScaleWaylandWheelSteps(int32_t steps, int32_t wheel_delta) {
  if (steps != 0) {
    return IsKdeWaylandSession() ? steps * kKdePortalWheelUnitsPerNotch : steps;
  }
  if (wheel_delta != 0) {
    const double units = IsKdeWaylandSession()
                             ? static_cast<double>(wheel_delta) *
                                   (static_cast<double>(kKdePortalWheelUnitsPerNotch) / 120.0)
                             : static_cast<double>(wheel_delta) / 120.0;
    const int32_t rounded = static_cast<int32_t>(std::lround(units));
    if (rounded != 0) return rounded;
    return wheel_delta > 0 ? 1 : -1;
  }
  return 0;
}

constexpr std::array<int, kMouseButtonCount> kWaylandButtons{
    BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA};

std::string MakeToken(const char* prefix) {
  const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
  return std::string(prefix) + "_" + std::to_string(now);
}

void LogDbusError(const char* action, DBusError* error) {
  if (action && error && dbus_error_is_set(error) &&
      strcmp(action, "NotifyPointerMotionAbsolute") == 0 && error->name &&
      strcmp(error->name, "org.freedesktop.DBus.Error.Failed") == 0 &&
      error->message && strcmp(error->message, "Invalid position") == 0) {
    return;
  }

  if (error && dbus_error_is_set(error)) {
    LOG_ERROR("{} failed: {}", action,
              error->name ? error->name : "unknown");
  } else {
    LOG_ERROR("{} failed", action);
  }
}

void AppendDictEntryString(DBusMessageIter* dict, const char* key,
                           const std::string& value) {
  DBusMessageIter entry;
  DBusMessageIter variant;
  const char* key_cstr = key;
  const char* value_cstr = value.c_str();

  dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
  dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key_cstr);
  dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &variant);
  dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value_cstr);
  dbus_message_iter_close_container(&entry, &variant);
  dbus_message_iter_close_container(dict, &entry);
}

void AppendDictEntryUint32(DBusMessageIter* dict, const char* key,
                           uint32_t value) {
  DBusMessageIter entry;
  DBusMessageIter variant;
  const char* key_cstr = key;

  dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
  dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key_cstr);
  dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "u", &variant);
  dbus_message_iter_append_basic(&variant, DBUS_TYPE_UINT32, &value);
  dbus_message_iter_close_container(&entry, &variant);
  dbus_message_iter_close_container(dict, &entry);
}

void AppendDictEntryBool(DBusMessageIter* dict, const char* key, bool value) {
  DBusMessageIter entry;
  DBusMessageIter variant;
  const char* key_cstr = key;
  dbus_bool_t bool_value = value ? TRUE : FALSE;

  dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
  dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key_cstr);
  dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &variant);
  dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN, &bool_value);
  dbus_message_iter_close_container(&entry, &variant);
  dbus_message_iter_close_container(dict, &entry);
}

void AppendEmptyOptionsDict(DBusMessageIter* iter) {
  DBusMessageIter options;
  dbus_message_iter_open_container(iter, DBUS_TYPE_ARRAY, "{sv}", &options);
  dbus_message_iter_close_container(iter, &options);
}

bool ReadPathLikeVariant(DBusMessageIter* variant, std::string* value) {
  if (!variant || !value) {
    return false;
  }

  const int type = dbus_message_iter_get_arg_type(variant);
  if (type == DBUS_TYPE_OBJECT_PATH || type == DBUS_TYPE_STRING) {
    const char* temp = nullptr;
    dbus_message_iter_get_basic(variant, &temp);
    if (temp && temp[0] != '\0') {
      *value = temp;
      return true;
    }
  }

  return false;
}

bool ReadUint32Like(DBusMessageIter* iter, uint32_t* value) {
  if (!iter || !value) {
    return false;
  }

  const int type = dbus_message_iter_get_arg_type(iter);
  if (type == DBUS_TYPE_UINT32) {
    uint32_t temp = 0;
    dbus_message_iter_get_basic(iter, &temp);
    *value = temp;
    return true;
  }

  if (type == DBUS_TYPE_INT32) {
    int32_t temp = 0;
    dbus_message_iter_get_basic(iter, &temp);
    if (temp < 0) {
      return false;
    }
    *value = static_cast<uint32_t>(temp);
    return true;
  }

  return false;
}

std::string BuildSessionHandleFromRequestPath(
    const std::string& request_path, const std::string& session_handle_token) {
  if (request_path.rfind(kPortalRequestPathPrefix, 0) != 0 ||
      session_handle_token.empty()) {
    return "";
  }

  const size_t sender_start = strlen(kPortalRequestPathPrefix);
  const size_t token_sep = request_path.find('/', sender_start);
  if (token_sep == std::string::npos || token_sep <= sender_start) {
    return "";
  }

  const std::string sender =
      request_path.substr(sender_start, token_sep - sender_start);
  if (sender.empty()) {
    return "";
  }

  return std::string(kPortalSessionPathPrefix) + sender + "/" +
         session_handle_token;
}

struct PortalResponseState {
  std::string sender;
  std::string request_path;
  bool received = false;
  DBusMessage* message = nullptr;
};

DBusHandlerResult HandlePortalResponseSignal(DBusConnection* connection,
                                             DBusMessage* message,
                                             void* user_data) {
  auto* state = static_cast<PortalResponseState*>(user_data);
  if (!state || !message) {
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  }

  if (!dbus_message_is_signal(message, kPortalRequestInterface, "Response")) {
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  }

  const char* path = dbus_message_get_path(message);
  if (!path || state->request_path != path ||
      !dbus_message_has_sender(message, state->sender.c_str())) {
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  }

  if (state->message) {
    dbus_message_unref(state->message);
    state->message = nullptr;
  }

  state->message = dbus_message_ref(message);
  state->received = true;
  return DBUS_HANDLER_RESULT_HANDLED;
}

DBusMessage* WaitForPortalResponse(DBusConnection* connection,
                                   const std::string& sender,
                                   const std::string& request_path,
                                   int timeout_ms = 120000) {
  if (!connection || request_path.empty()) {
    return nullptr;
  }

  PortalResponseState state;
  state.sender = sender;
  state.request_path = request_path;

  DBusError error;
  dbus_error_init(&error);

  const std::string match_rule =
      "type='signal',interface='" + std::string(kPortalRequestInterface) +
      "',member='Response',path='" + request_path + "'";
  dbus_bus_add_match(connection, match_rule.c_str(), &error);
  if (dbus_error_is_set(&error)) {
    LogDbusError("dbus_bus_add_match", &error);
    dbus_error_free(&error);
    return nullptr;
  }

  dbus_connection_add_filter(connection, HandlePortalResponseSignal, &state,
                             nullptr);

  auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (!state.received && std::chrono::steady_clock::now() < deadline) {
    dbus_connection_read_write(connection, 100);
    while (dbus_connection_dispatch(connection) == DBUS_DISPATCH_DATA_REMAINS) {
    }
  }

  dbus_connection_remove_filter(connection, HandlePortalResponseSignal, &state);

  DBusError remove_error;
  dbus_error_init(&remove_error);
  dbus_bus_remove_match(connection, match_rule.c_str(), &remove_error);
  if (dbus_error_is_set(&remove_error)) {
    dbus_error_free(&remove_error);
  }

  return state.message;
}

bool ExtractRequestPath(DBusMessage* reply, std::string* request_path) {
  if (!reply || !request_path) {
    return false;
  }

  const char* path = nullptr;
  DBusError error;
  dbus_error_init(&error);
  const dbus_bool_t ok = dbus_message_get_args(
      reply, &error, DBUS_TYPE_OBJECT_PATH, &path, DBUS_TYPE_INVALID);
  if (!ok || !path) {
    LogDbusError("dbus_message_get_args(request_path)", &error);
    dbus_error_free(&error);
    return false;
  }

  *request_path = path;
  return true;
}

bool ExtractPortalResponse(DBusMessage* message, uint32_t* response_code,
                           DBusMessageIter* results_array) {
  if (!message || !response_code || !results_array) {
    return false;
  }

  DBusMessageIter iter;
  if (!dbus_message_iter_init(message, &iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_UINT32) {
    return false;
  }

  dbus_message_iter_get_basic(&iter, response_code);
  if (!dbus_message_iter_next(&iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY) {
    return false;
  }

  *results_array = iter;
  return true;
}

bool SendPortalRequestAndHandleResponse(
    DBusConnection* connection, const char* interface_name,
    const char* method_name, const char* action_name,
    const std::function<bool(DBusMessage*)>& append_message_args,
    const std::function<bool(uint32_t, DBusMessageIter*)>& handle_results,
    std::string* request_path_out = nullptr, bool* unavailable = nullptr) {
  if (!connection || !interface_name || interface_name[0] == '\0' ||
      !method_name || method_name[0] == '\0') {
    return false;
  }

  DBusMessage* message = dbus_message_new_method_call(
      kPortalBusName, kPortalObjectPath, interface_name, method_name);
  if (!message) {
    LOG_ERROR("Failed to allocate {} message", method_name);
    return false;
  }

  if (append_message_args && !append_message_args(message)) {
    dbus_message_unref(message);
    LOG_ERROR("{} arguments are malformed", method_name);
    return false;
  }

  DBusError error;
  dbus_error_init(&error);
  DBusMessage* reply = dbus_connection_send_with_reply_and_block(
      connection, message, -1, &error);
  dbus_message_unref(message);
  if (!reply) {
    if (unavailable) {
      *unavailable = dbus_error_has_name(&error, DBUS_ERROR_SERVICE_UNKNOWN) ||
                     dbus_error_has_name(&error, DBUS_ERROR_UNKNOWN_METHOD) ||
                     dbus_error_has_name(&error, DBUS_ERROR_UNKNOWN_INTERFACE);
    }
    LogDbusError(action_name ? action_name : method_name, &error);
    dbus_error_free(&error);
    return false;
  }

  std::string request_path;
  const bool got_request_path = ExtractRequestPath(reply, &request_path);
  const char* sender = dbus_message_get_sender(reply);
  const std::string owner = sender ? sender : "";
  dbus_message_unref(reply);
  if (!got_request_path || owner.empty()) {
    return false;
  }
  if (request_path_out) {
    *request_path_out = request_path;
  }

  DBusMessage* response = WaitForPortalResponse(connection, owner, request_path);
  if (!response) {
    LOG_ERROR("Timed out waiting for {} response", method_name);
    return false;
  }

  uint32_t response_code = 1;
  DBusMessageIter results;
  const bool parsed = dbus_message_has_signature(response, "ua{sv}") &&
                      ExtractPortalResponse(response, &response_code, &results);
  if (!parsed) {
    dbus_message_unref(response);
    LOG_ERROR("{} response was malformed", method_name);
    return false;
  }

  const bool ok = handle_results ? handle_results(response_code, &results)
                                 : (response_code == 0);
  dbus_message_unref(response);
  return ok;
}

}  // namespace
#endif

bool PlatformMouseController::InitWaylandPortal() {
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
  CleanupWaylandPortal();

  wayland_portal_unavailable_ = false;
  auto attach_shared_session =
      [this](const SharedWaylandPortalSessionInfo& shared_session) {
        dbus_connection_ = shared_session.connection;
        wayland_session_handle_ = shared_session.session_handle;
        wayland_touch_granted_ = shared_session.touch_granted;
        wayland_absolute_stream_id_ = shared_session.stream.id;
        wayland_portal_space_width_ = shared_session.stream.width;
        wayland_portal_space_height_ = shared_session.stream.height;
        wayland_absolute_scale_ = shared_session.stream.absolute_scale;
        last_display_index_ = -1;
        logged_wayland_display_info_ = false;
        last_logged_wayland_stream_ = 0;
        last_logged_wayland_width_ = 0;
        last_logged_wayland_height_ = 0;
        wayland_absolute_disabled_logged_ = false;
        using_shared_wayland_session_ = true;
        LOG_INFO(
            "Mouse controller attached to shared Wayland portal session, "
            "stream_id={}, portal_space={}x{}",
            wayland_absolute_stream_id_, wayland_portal_space_width_,
            wayland_portal_space_height_);
        return true;
      };

  SharedWaylandPortalSessionInfo shared_session;
  if (AcquireSharedWaylandPortalSession(true, &shared_session)) {
    return attach_shared_session(shared_session);
  }
  if (require_shared_wayland_session_) return false;

  const auto wait_deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(800);
  bool waiting_logged = false;
  while (std::chrono::steady_clock::now() < wait_deadline) {
    if (AcquireSharedWaylandPortalSession(true, &shared_session)) {
      return attach_shared_session(shared_session);
    }

    if (!waiting_logged) {
      waiting_logged = true;
      LOG_INFO(
          "Waiting for shared Wayland portal session from screen "
          "capturer before creating a standalone mouse session");
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }

  if (waiting_logged) {
    LOG_WARN(
        "Shared Wayland portal session did not appear in time; falling "
        "back to standalone mouse portal session");
  }

  if (AcquireSharedWaylandPortalSession(true, &shared_session)) {
    return attach_shared_session(shared_session);
  }

  DBusError error;
  dbus_error_init(&error);

  dbus_connection_ = dbus_bus_get_private(DBUS_BUS_SESSION, &error);
  if (!dbus_connection_) {
    wayland_portal_unavailable_ = dbus_error_has_name(&error, DBUS_ERROR_NO_SERVER) ||
                                  dbus_error_has_name(&error, DBUS_ERROR_FILE_NOT_FOUND) ||
                                  dbus_error_has_name(&error, DBUS_ERROR_NOT_SUPPORTED);
    LogDbusError("dbus_bus_get_private", &error);
    dbus_error_free(&error);
    return false;
  }
  dbus_connection_set_exit_on_disconnect(dbus_connection_, FALSE);

  const std::string session_handle_token = MakeToken("crossdesk_mouse_session");
  std::string request_path;
  const bool create_ok = SendPortalRequestAndHandleResponse(
      dbus_connection_, kPortalRemoteDesktopInterface, "CreateSession",
      "CreateSession",
      [&](DBusMessage* message) {
        DBusMessageIter iter;
        DBusMessageIter options;
        dbus_message_iter_init_append(message, &iter);
        dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}",
                                         &options);
        AppendDictEntryString(&options, "session_handle_token",
                              session_handle_token);
        AppendDictEntryString(&options, "handle_token",
                              MakeToken("crossdesk_mouse_req"));
        dbus_message_iter_close_container(&iter, &options);
        return true;
      },
      [&](uint32_t response_code, DBusMessageIter* results) {
        if (response_code != 0) {
          LOG_ERROR("RemoteDesktop.CreateSession denied, response={}",
                    response_code);
          return false;
        }

        DBusMessageIter dict;
        dbus_message_iter_recurse(results, &dict);
        while (dbus_message_iter_get_arg_type(&dict) != DBUS_TYPE_INVALID) {
          if (dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY) {
            DBusMessageIter entry;
            dbus_message_iter_recurse(&dict, &entry);

            const char* key = nullptr;
            dbus_message_iter_get_basic(&entry, &key);
            if (key && dbus_message_iter_next(&entry) &&
                dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_VARIANT &&
                strcmp(key, "session_handle") == 0) {
              DBusMessageIter variant;
              std::string parsed_handle;
              dbus_message_iter_recurse(&entry, &variant);
              if (ReadPathLikeVariant(&variant, &parsed_handle) &&
                  !parsed_handle.empty()) {
                wayland_session_handle_ = parsed_handle;
                break;
              }
            }
          }
          dbus_message_iter_next(&dict);
        }
        return true;
      },
      &request_path, &wayland_portal_unavailable_);

  if (!create_ok) {
    CleanupWaylandPortal();
    return false;
  }

  if (wayland_session_handle_.empty()) {
    wayland_session_handle_ =
        BuildSessionHandleFromRequestPath(request_path, session_handle_token);
  }

  if (wayland_session_handle_.empty()) {
    LOG_ERROR("RemoteDesktop.CreateSession did not return session handle");
    CleanupWaylandPortal();
    return false;
  }

  const char* session_handle = wayland_session_handle_.c_str();
  PortalConsent consent(PortalScope::Sharing);
  const bool select_ok = SendPortalRequestAndHandleResponse(
      dbus_connection_, kPortalRemoteDesktopInterface, "SelectDevices",
      "SelectDevices",
      [&](DBusMessage* message) {
        DBusMessageIter iter;
        DBusMessageIter options;
        dbus_message_iter_init_append(message, &iter);
        dbus_message_iter_append_basic(&iter, DBUS_TYPE_OBJECT_PATH,
                                       &session_handle);
        dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}",
                                         &options);
        AppendDictEntryUint32(&options, "types", kRemoteDesktopDevicePointer);
        if (RememberPortalPermission(PortalScope::Sharing))
          consent.AppendOptions(QueryWaylandPortals(dbus_connection_), &options,
                                kRemoteDesktopDevicePointer);
        AppendDictEntryString(&options, "handle_token",
                              MakeToken("crossdesk_mouse_req"));
        dbus_message_iter_close_container(&iter, &options);
        return true;
      },
      [](uint32_t response_code, DBusMessageIter*) {
        if (response_code != 0) {
          LOG_ERROR("RemoteDesktop.SelectDevices denied, response={}",
                    response_code);
          return false;
        }
        return true;
      });

  if (!select_ok) {
    CleanupWaylandPortal();
    return false;
  }

  const bool select_sources_ok = SendPortalRequestAndHandleResponse(
      dbus_connection_, kPortalScreenCastInterface, "SelectSources",
      "SelectSources",
      [&](DBusMessage* message) {
        DBusMessageIter iter;
        DBusMessageIter options;
        dbus_message_iter_init_append(message, &iter);
        dbus_message_iter_append_basic(&iter, DBUS_TYPE_OBJECT_PATH,
                                       &session_handle);
        dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}",
                                         &options);
        AppendDictEntryUint32(&options, "types", kScreenCastSourceMonitor);
        AppendDictEntryBool(&options, "multiple", false);
        AppendDictEntryString(&options, "handle_token",
                              MakeToken("crossdesk_mouse_req"));
        dbus_message_iter_close_container(&iter, &options);
        return true;
      },
      [](uint32_t response_code, DBusMessageIter*) {
        if (response_code != 0) {
          LOG_ERROR("ScreenCast.SelectSources denied, response={}",
                    response_code);
          return false;
        }
        return true;
      });

  if (!select_sources_ok) {
    CleanupWaylandPortal();
    return false;
  }

  const char* parent_window = "";
  bool pointer_granted = false;
  const bool start_ok = SendPortalRequestAndHandleResponse(
      dbus_connection_, kPortalRemoteDesktopInterface, "Start", "Start",
      [&](DBusMessage* message) {
        DBusMessageIter iter;
        DBusMessageIter options;
        dbus_message_iter_init_append(message, &iter);
        dbus_message_iter_append_basic(&iter, DBUS_TYPE_OBJECT_PATH,
                                       &session_handle);
        dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &parent_window);
        dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}",
                                         &options);
        AppendDictEntryString(&options, "handle_token",
                              MakeToken("crossdesk_mouse_req"));
        dbus_message_iter_close_container(&iter, &options);
        return true;
      },
      [&](uint32_t response_code, DBusMessageIter* results) {
        if (response_code != 0) {
          LOG_ERROR("RemoteDesktop.Start denied, response={}", response_code);
          return false;
        }

        uint32_t granted_devices = 0;
        WaylandPortalStream stream;
        DBusMessageIter dict;
        dbus_message_iter_recurse(results, &dict);
        while (dbus_message_iter_get_arg_type(&dict) != DBUS_TYPE_INVALID) {
          if (dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY) {
            DBusMessageIter entry;
            dbus_message_iter_recurse(&dict, &entry);

            const char* key = nullptr;
            dbus_message_iter_get_basic(&entry, &key);
            if (key && dbus_message_iter_next(&entry) &&
                dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_VARIANT) {
              DBusMessageIter variant;
              dbus_message_iter_recurse(&entry, &variant);
              if (strcmp(key, "devices") == 0) {
                ReadUint32Like(&variant, &granted_devices);
              } else if (strcmp(key, "streams") == 0) {
                stream = ReadWaylandPortalStream(
                    dbus_connection_, wayland_session_handle_, &variant);
              }
            }
          }
          dbus_message_iter_next(&dict);
        }

        pointer_granted = (granted_devices & kRemoteDesktopDevicePointer) != 0;
        if (!pointer_granted) {
          LOG_ERROR(
              "RemoteDesktop.Start granted devices mask={}, pointer not "
              "allowed",
              granted_devices);
          return false;
        }
        if (stream.id == 0) {
          LOG_ERROR(
              "RemoteDesktop.Start did not return a screencast stream id");
          return false;
        }
        consent.Granted(results, granted_devices);
        wayland_absolute_stream_id_ = stream.id;
        wayland_portal_space_width_ = stream.width;
        wayland_portal_space_height_ = stream.height;
        wayland_absolute_scale_ = stream.absolute_scale;
        wayland_absolute_disabled_logged_ = false;
        LOG_INFO("Wayland mouse absolute stream id={}, portal_space={}x{}",
                 wayland_absolute_stream_id_, wayland_portal_space_width_,
                 wayland_portal_space_height_);
        return true;
      });

  if (!start_ok) {
    CleanupWaylandPortal();
    return false;
  }

  if (!pointer_granted) {
    LOG_ERROR("RemoteDesktop session started without pointer permission");
    CleanupWaylandPortal();
    return false;
  }
  if (wayland_absolute_stream_id_ == 0) {
    LOG_ERROR("Wayland absolute stream id is missing after Start");
    CleanupWaylandPortal();
    return false;
  }

  last_display_index_ = -1;
  logged_wayland_display_info_ = false;
  last_logged_wayland_stream_ = 0;
  last_logged_wayland_width_ = 0;
  last_logged_wayland_height_ = 0;
  wayland_absolute_disabled_logged_ = false;
  return true;
#else
  return false;
#endif
}

void PlatformMouseController::CleanupWaylandPortal() {
  wayland_touch_granted_ = false;
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
  if (using_shared_wayland_session_) {
    DBusConnection* close_connection = nullptr;
    std::string close_session_handle;
    ReleaseSharedWaylandPortalSession(&close_connection, &close_session_handle);
    if (close_connection) {
      CloseWaylandPortalSessionAndConnection(close_connection,
                                             close_session_handle,
                                             "RemoteDesktop.Session.Close");
    }
    dbus_connection_ = nullptr;
  } else if (dbus_connection_) {
    CloseWaylandPortalSessionAndConnection(dbus_connection_,
                                           wayland_session_handle_,
                                           "RemoteDesktop.Session.Close");
    dbus_connection_ = nullptr;
  }
#endif

  use_wayland_portal_ = false;
  wayland_session_handle_.clear();
  last_display_index_ = -1;
  logged_wayland_display_info_ = false;
  last_logged_wayland_stream_ = 0;
  last_logged_wayland_width_ = 0;
  last_logged_wayland_height_ = 0;
  wayland_absolute_disabled_logged_ = false;
  wayland_absolute_stream_id_ = 0;
  wayland_portal_space_width_ = 0;
  wayland_portal_space_height_ = 0;
  wayland_absolute_scale_ = 1.0;
  using_shared_wayland_session_ = false;
}

int PlatformMouseController::SendWaylandMouseCommand(const Mouse& mouse, int display_index,
                                                    bool require_absolute) {
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
  if (!dbus_connection_ || wayland_session_handle_.empty()) {
    return -1;
  }

  const int index = MouseButtonIndex(mouse.flag);
  if (index >= 0) {
    const auto state = IsMouseButtonUp(mouse.flag) ? kPointerReleased : kPointerPressed;
    return NotifyWaylandPointerButton(kWaylandButtons[index], state) ? 0 : -3;
  }

  switch (mouse.flag) {
    case MouseFlag::move: {
      if (mouse.relative) {
        if (!NotifyWaylandPointerMotion(mouse.dx, mouse.dy)) return -1;
        // The last absolute position no longer describes the portal cursor.
        last_display_index_ = -1;
        return 0;
      }
      if (display_index < 0 ||
          display_index >= static_cast<int>(display_info_list_.size())) {
        LOG_ERROR("Invalid display index for Wayland mouse move: {}",
                  display_index);
        return -2;
      }
      if (wayland_absolute_stream_id_ == 0) {
        if (!wayland_absolute_disabled_logged_) {
          wayland_absolute_disabled_logged_ = true;
          LOG_ERROR(
              "Wayland absolute pointer stream id is missing; cannot send "
              "pointer motion");
        }
        return -3;
      }
      const DisplayInfo& display = display_info_list_[display_index];
      const int width = wayland_portal_space_width_ > 0
                            ? wayland_portal_space_width_
                            : display.width;
      const int height = wayland_portal_space_height_ > 0
                             ? wayland_portal_space_height_
                             : display.height;
      if (width <= 1 || height <= 1 || !std::isfinite(mouse.x) ||
          !std::isfinite(mouse.y))
        return -2;

      const double scale = wayland_absolute_scale_;
      auto logical_coordinate = [scale](double normalized, int extent) {
        return std::clamp(normalized * extent, 0.0,
                          std::max(0.0, extent - 1.0 / scale));
      };
      const double x = logical_coordinate(mouse.x, width);
      const double y = logical_coordinate(mouse.y, height);
      const bool known = last_display_index_ == display_index;
      const double dx = x - last_wayland_x_;
      const double dy = y - last_wayland_y_;
      const bool moved = dx != 0.0 || dy != 0.0;
      if (known && !moved && !require_absolute) return 0;

      // Mutter expects stream pixels, but the portal rejects coordinates
      // outside its logical bounds. From the closest legal pixel, relative
      // motion uses logical units and reaches the remainder of the same
      // monitor.
      const double pixel_x = x * scale;
      const double pixel_y = y * scale;
      const bool outside = pixel_x >= width || pixel_y >= height;
      bool sent;
      if (outside && known && (!require_absolute || pressed_buttons_ != 0)) {
        // Keep continuous motion and drags from jumping back to the anchor.
        sent = !moved || NotifyWaylandPointerMotion(dx, dy);
      } else {
        const double anchor_x = pixel_x >= width ? width - 1.0 : pixel_x;
        const double anchor_y = pixel_y >= height ? height - 1.0 : pixel_y;
        sent = NotifyWaylandPointerMotionAbsolute(wayland_absolute_stream_id_,
                                                  anchor_x, anchor_y);
        if (sent && outside) {
          sent = NotifyWaylandPointerMotion((pixel_x - anchor_x) / scale,
                                            (pixel_y - anchor_y) / scale);
        } else if (!sent && !require_absolute && known && moved) {
          sent = NotifyWaylandPointerMotion(dx, dy);
        }
      }
      if (!sent) {
        // The absolute step can succeed even when the relative step fails.
        last_display_index_ = -1;
        if (!wayland_absolute_disabled_logged_) {
          wayland_absolute_disabled_logged_ = true;
          LOG_ERROR("Wayland portal pointer positioning failed");
        }
        return -3;
      }
      last_display_index_ = display_index;
      last_wayland_x_ = x;
      last_wayland_y_ = y;
      wayland_absolute_disabled_logged_ = false;
      return 0;
    }
    case MouseFlag::wheel_vertical: {
      const int32_t steps = ScaleWaylandWheelSteps(mouse.s, mouse.wheel_delta);
      if (steps == 0) {
        return 0;
      }
      if (!NotifyWaylandPointerAxisDiscrete(kPointerAxisVertical, steps)) {
        return -3;
      }
      break;
    }
    case MouseFlag::wheel_horizontal: {
      const int32_t steps = ScaleWaylandWheelSteps(mouse.s, mouse.wheel_delta);
      if (steps == 0) {
        return 0;
      }
      if (!NotifyWaylandPointerAxisDiscrete(kPointerAxisHorizontal, steps)) {
        return -3;
      }
      break;
    }
    default:
      return -1;
  }

  return 0;
#else
  (void)mouse;
  (void)require_absolute;
  (void)display_index;
  return -1;
#endif
}

bool PlatformMouseController::NotifyWaylandPointerMotion(double dx, double dy) {
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
  return SendWaylandPortalVoidCall(
      "NotifyPointerMotion", [&](DBusMessageIter* iter) {
        const char* session_handle = wayland_session_handle_.c_str();
        dbus_message_iter_append_basic(iter, DBUS_TYPE_OBJECT_PATH,
                                       &session_handle);
        AppendEmptyOptionsDict(iter);
        dbus_message_iter_append_basic(iter, DBUS_TYPE_DOUBLE, &dx);
        dbus_message_iter_append_basic(iter, DBUS_TYPE_DOUBLE, &dy);
      });
#else
  (void)dx;
  (void)dy;
  return false;
#endif
}

bool PlatformMouseController::InjectWaylandTouch(const std::vector<TouchContact>& frame,
                                                const DisplayInfo& display) {
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
  if (!wayland_touch_granted_ || !using_shared_wayland_session_ ||
      reinterpret_cast<uintptr_t>(display.handle) != wayland_absolute_stream_id_) return false;
  const int width = wayland_portal_space_width_ > 0 ? wayland_portal_space_width_ : display.width;
  const int height = wayland_portal_space_height_ > 0 ? wayland_portal_space_height_ : display.height;
  for (const auto& p : frame) {
    if (p.phase == TouchPhase::stationary) continue;
    const uint32_t slot = p.id, bit = 1u << slot;
    const bool ending = p.phase == TouchPhase::up || p.phase == TouchPhase::cancel;
    if (p.phase != TouchPhase::down && !(touch_slots_ & bit)) continue;
    const char* method = ending ? "NotifyTouchUp" :
        p.phase == TouchPhase::down ? "NotifyTouchDown" : "NotifyTouchMotion";
    if (!SendWaylandPortalVoidCall(method, [&](DBusMessageIter* iter) {
      const char* session = wayland_session_handle_.c_str();
      dbus_message_iter_append_basic(iter, DBUS_TYPE_OBJECT_PATH, &session);
      AppendEmptyOptionsDict(iter);
      if (!ending) dbus_message_iter_append_basic(iter, DBUS_TYPE_UINT32, &wayland_absolute_stream_id_);
      dbus_message_iter_append_basic(iter, DBUS_TYPE_UINT32, &slot);
      if (!ending) {
        const double x = p.x * (width - 1);
        const double y = p.y * (height - 1);
        dbus_message_iter_append_basic(iter, DBUS_TYPE_DOUBLE, &x);
        dbus_message_iter_append_basic(iter, DBUS_TYPE_DOUBLE, &y);
      }
    })) return false;
    if (ending) touch_slots_ &= ~bit; else touch_slots_ |= bit;
  }
  return true;
#else
  return false;
#endif
}

bool PlatformMouseController::NotifyWaylandPointerMotionAbsolute(uint32_t stream,
                                                         double x, double y) {
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
  return SendWaylandPortalVoidCall(
      "NotifyPointerMotionAbsolute", [&](DBusMessageIter* iter) {
        const char* session_handle = wayland_session_handle_.c_str();
        uint32_t stream_id = stream;
        dbus_message_iter_append_basic(iter, DBUS_TYPE_OBJECT_PATH,
                                       &session_handle);
        AppendEmptyOptionsDict(iter);
        dbus_message_iter_append_basic(iter, DBUS_TYPE_UINT32, &stream_id);
        dbus_message_iter_append_basic(iter, DBUS_TYPE_DOUBLE, &x);
        dbus_message_iter_append_basic(iter, DBUS_TYPE_DOUBLE, &y);
      });
#else
  (void)stream;
  (void)x;
  (void)y;
  return false;
#endif
}

bool PlatformMouseController::NotifyWaylandPointerButton(int button, uint32_t state) {
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
  return SendWaylandPortalVoidCall(
      "NotifyPointerButton", [&](DBusMessageIter* iter) {
        const char* session_handle = wayland_session_handle_.c_str();
        int32_t btn = button;
        uint32_t btn_state = state;
        dbus_message_iter_append_basic(iter, DBUS_TYPE_OBJECT_PATH,
                                       &session_handle);
        AppendEmptyOptionsDict(iter);
        dbus_message_iter_append_basic(iter, DBUS_TYPE_INT32, &btn);
        dbus_message_iter_append_basic(iter, DBUS_TYPE_UINT32, &btn_state);
      });
#else
  (void)button;
  (void)state;
  return false;
#endif
}

bool PlatformMouseController::NotifyWaylandPointerAxisDiscrete(uint32_t axis,
                                                       int32_t steps) {
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
  return SendWaylandPortalVoidCall(
      "NotifyPointerAxisDiscrete", [&](DBusMessageIter* iter) {
        const char* session_handle = wayland_session_handle_.c_str();
        uint32_t axis_id = axis;
        int32_t discrete_steps = steps;
        dbus_message_iter_append_basic(iter, DBUS_TYPE_OBJECT_PATH,
                                       &session_handle);
        AppendEmptyOptionsDict(iter);
        dbus_message_iter_append_basic(iter, DBUS_TYPE_UINT32, &axis_id);
        dbus_message_iter_append_basic(iter, DBUS_TYPE_INT32, &discrete_steps);
      });
#else
  (void)axis;
  (void)steps;
  return false;
#endif
}

bool PlatformMouseController::SendWaylandPortalVoidCall(
    const char* method_name,
    const std::function<void(DBusMessageIter*)>& append_args) {
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
  if (!dbus_connection_ || !method_name || method_name[0] == '\0') {
    return false;
  }

  DBusMessage* message =
      dbus_message_new_method_call(kPortalBusName, kPortalObjectPath,
                                   kPortalRemoteDesktopInterface, method_name);
  if (!message) {
    LOG_ERROR("Failed to allocate {} message", method_name);
    return false;
  }

  DBusMessageIter iter;
  dbus_message_iter_init_append(message, &iter);
  if (append_args) {
    append_args(&iter);
  }

  DBusError error;
  dbus_error_init(&error);
  DBusMessage* reply = dbus_connection_send_with_reply_and_block(
      dbus_connection_, message, 5000, &error);
  dbus_message_unref(message);
  if (!reply) {
    LogDbusError(method_name, &error);
    dbus_error_free(&error);
    return false;
  }

  if (dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_ERROR) {
    const char* error_name = dbus_message_get_error_name(reply);
    LOG_ERROR("{} returned DBus error: {}", method_name,
              error_name ? error_name : "unknown");
    dbus_message_unref(reply);
    return false;
  }

  dbus_message_unref(reply);
  return true;
#else
  (void)method_name;
  (void)append_args;
  return false;
#endif
}

}  // namespace crossdesk
