#include "features/devices/screen_sharing_power.h"

#include "rd_log.h"

#ifdef _WIN32
#include <windows.h>
#include "interactive_desktop.h"
#elif defined(__APPLE__)
#include <IOKit/pwr_mgt/IOPMLib.h>
#elif defined(__linux__) && !defined(__OHOS__)
#include <X11/Xlib.h>
#include <X11/extensions/dpms.h>
#include <dbus/dbus.h>
#include <unistd.h>

#include "platform.h"
#include "platform/linux/common/x11_error_trap.h"
#else
#include <SDL3/SDL.h>
#endif

namespace crossdesk {

#if defined(__linux__) && !defined(__OHOS__)
namespace {

constexpr const char* kApplication = "CrossDesk";
constexpr const char* kReason = "Sharing the desktop with a remote controller";
constexpr int kDbusTimeoutMs = 1000;

struct ConnectionCloser {
  void operator()(DBusConnection* connection) const {
    dbus_connection_close(connection);
    dbus_connection_unref(connection);
  }
};
using BusConnection = std::unique_ptr<DBusConnection, ConnectionCloser>;
using BusMessage = std::unique_ptr<DBusMessage, decltype(&dbus_message_unref)>;

BusConnection OpenBus(DBusBusType type) {
  DBusError error;
  dbus_error_init(&error);
  BusConnection connection(dbus_bus_get_private(type, &error));
  if (connection) {
    dbus_connection_set_exit_on_disconnect(connection.get(), false);
  } else {
    LOG_WARN("Cannot connect to power management bus: {}",
             error.message ? error.message : "unknown error");
  }
  dbus_error_free(&error);
  return connection;
}

BusMessage Call(DBusConnection* connection, DBusMessage* message) {
  return BusMessage(dbus_connection_send_with_reply_and_block(
                        connection, message, kDbusTimeoutMs, nullptr),
                    dbus_message_unref);
}

void WakeX11Display() {
  std::unique_ptr<Display, decltype(&XCloseDisplay)> display(
      XOpenDisplay(nullptr), XCloseDisplay);
  if (!display) return;
  ScopedX11ErrorTrap trap(display.get());
  XResetScreenSaver(display.get());
  int event_base, error_base;
  CARD16 level;
  BOOL enabled;
  if (DPMSQueryExtension(display.get(), &event_base, &error_base) &&
      DPMSInfo(display.get(), &level, &enabled) && enabled && level != DPMSModeOn)
    DPMSForceLevel(display.get(), DPMSModeOn);
  if (trap.SyncAndGetError())
    LOG_WARN("Cannot wake the X11 display for screen sharing");
}

BusMessage MutterPowerProperty(const char* method) {
  const char* interface = "org.gnome.Mutter.DisplayConfig";
  const char* property = "PowerSaveMode";
  BusMessage message(dbus_message_new_method_call(interface,
      "/org/gnome/Mutter/DisplayConfig", DBUS_INTERFACE_PROPERTIES, method),
      dbus_message_unref);
  if (message) {
    dbus_message_set_auto_start(message.get(), false);
    if (!dbus_message_append_args(message.get(), DBUS_TYPE_STRING, &interface,
                                 DBUS_TYPE_STRING, &property, DBUS_TYPE_INVALID))
      message.reset();
  }
  return message;
}

bool WakeMutterDisplay(DBusConnection* session) {
  auto get = MutterPowerProperty("Get");
  if (!get) return false;
  auto reply = Call(session, get.get());
  DBusMessageIter outer, value;
  if (!reply || !dbus_message_iter_init(reply.get(), &outer) ||
      dbus_message_iter_get_arg_type(&outer) != DBUS_TYPE_VARIANT)
    return false;
  dbus_message_iter_recurse(&outer, &value);
  if (dbus_message_iter_get_arg_type(&value) != DBUS_TYPE_INT32) return false;
  dbus_int32_t mode;
  dbus_message_iter_get_basic(&value, &mode);
  if (mode == 0) return true;
  if (mode < 1 || mode > 3) return false;  // -1 means unsupported.

  auto set = MutterPowerProperty("Set");
  if (!set) return false;
  dbus_message_iter_init_append(set.get(), &outer);
  const dbus_int32_t on = 0;
  return dbus_message_iter_open_container(&outer, DBUS_TYPE_VARIANT, "i", &value) &&
         dbus_message_iter_append_basic(&value, DBUS_TYPE_INT32, &on) &&
         dbus_message_iter_close_container(&outer, &value) && Call(session, set.get());
}

bool WakeWaylandDisplay(DBusConnection* session) {
  if (WakeMutterDisplay(session)) return true;
  const char* service = "org.kde.Solid.PowerManagement";
  BusMessage message(dbus_message_new_method_call(service,
      "/org/kde/Solid/PowerManagement", service, "wakeup"), dbus_message_unref);
  if (!message) return false;
  dbus_message_set_auto_start(message.get(), false);
  return static_cast<bool>(Call(session, message.get()));
}

}  // namespace
#endif

struct ScreenSharingPower::Impl {
#ifdef _WIN32
  HANDLE request = INVALID_HANDLE_VALUE;
  bool display = false;
  bool system = false;

  void Start() {
    // Reset the display idle timer once, including in the unattended host's
    // console session. The handle-based requests below cover the session lifetime.
    if (!SetThreadExecutionState(ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED))
      LOG_WARN("Cannot wake the display for screen sharing");
    wchar_t reason_text[] = L"CrossDesk is sharing the desktop";
    REASON_CONTEXT reason{};
    reason.Version = POWER_REQUEST_CONTEXT_VERSION;
    reason.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
    reason.Reason.SimpleReasonString = reason_text;
    request = PowerCreateRequest(&reason);
    if (request == INVALID_HANDLE_VALUE) {
      LOG_WARN("Cannot create screen sharing power request: {}", GetLastError());
    } else {
      // Handle-based requests also work in the unattended host, which has no
      // SDL video subsystem, and do not depend on the calling thread's lifetime.
      system = PowerSetRequest(request, PowerRequestSystemRequired) != 0;
      if (!system)
        LOG_WARN("Cannot prevent system idle sleep: {}", GetLastError());
      display = PowerSetRequest(request, PowerRequestDisplayRequired) != 0;
      if (!display)
        LOG_WARN("Cannot prevent display idle sleep: {}", GetLastError());
    }
    // SetThreadExecutionState/PowerSetRequest prevent future idle sleep, but on
    // Windows 10/11 they often do not wake an already sleeping monitor.
    if (IsCurrentSessionUserDesktopActive()) {
      INPUT wake{};
      wake.type = INPUT_MOUSE;
      wake.mi.dwFlags = MOUSEEVENTF_MOVE;
      SendInput(1, &wake, sizeof(INPUT));
    }
  }

  void Stop() {
    if (request == INVALID_HANDLE_VALUE) return;
    if (display) PowerClearRequest(request, PowerRequestDisplayRequired);
    if (system) PowerClearRequest(request, PowerRequestSystemRequired);
    CloseHandle(request);
    request = INVALID_HANDLE_VALUE;
    display = system = false;
  }
#elif defined(__APPLE__)
  IOPMAssertionID display = kIOPMNullAssertionID;
  IOPMAssertionID system = kIOPMNullAssertionID;
  IOPMAssertionID user_activity = kIOPMNullAssertionID;

  void Start() {
    const auto reason = CFSTR("CrossDesk is sharing the desktop");
    auto result = IOPMAssertionCreateWithName(
        kIOPMAssertionTypePreventUserIdleSystemSleep, kIOPMAssertionLevelOn,
        reason, &system);
    if (result != kIOReturnSuccess)
      LOG_WARN("Cannot prevent system idle sleep: {}", result);
    result = IOPMAssertionCreateWithName(
        kIOPMAssertionTypePreventUserIdleDisplaySleep, kIOPMAssertionLevelOn,
        reason, &display);
    if (result != kIOReturnSuccess)
      LOG_WARN("Cannot prevent display idle sleep: {}", result);

    // The idle-sleep assertion cannot turn an already sleeping display on.
    // Wake it so ScreenCaptureKit can enumerate it on a locked reconnect.
    result = IOPMAssertionDeclareUserActivity(
        CFSTR("CrossDesk remote controller connected"), kIOPMUserActiveRemote,
        &user_activity);
    if (result != kIOReturnSuccess)
      LOG_WARN("Cannot wake the display for screen sharing: {}", result);
  }

  void Stop() {
    if (user_activity != kIOPMNullAssertionID)
      IOPMAssertionRelease(user_activity);
    if (display != kIOPMNullAssertionID) IOPMAssertionRelease(display);
    if (system != kIOPMNullAssertionID) IOPMAssertionRelease(system);
    user_activity = display = system = kIOPMNullAssertionID;
  }
#elif defined(__linux__) && !defined(__OHOS__)
  BusConnection session;
  dbus_uint32_t cookie = 0;
  bool desktop_inhibited = false;
  bool gnome = false;
  int sleep_fd = -1;

  bool InhibitDesktop(bool use_gnome) {
    const char* service = use_gnome ? "org.gnome.SessionManager"
                                    : "org.freedesktop.ScreenSaver";
    const char* path = use_gnome ? "/org/gnome/SessionManager"
                                : "/org/freedesktop/ScreenSaver";
    BusMessage message(dbus_message_new_method_call(service, path, service,
                                                    "Inhibit"),
                       dbus_message_unref);
    if (!message) return false;
    dbus_bool_t appended;
    if (use_gnome) {
      const dbus_uint32_t window = 0;
      const dbus_uint32_t flags = 4 | 8;  // Suspend and session idle.
      appended = dbus_message_append_args(
          message.get(), DBUS_TYPE_STRING, &kApplication, DBUS_TYPE_UINT32,
          &window, DBUS_TYPE_STRING, &kReason, DBUS_TYPE_UINT32, &flags,
          DBUS_TYPE_INVALID);
    } else {
      appended = dbus_message_append_args(
          message.get(), DBUS_TYPE_STRING, &kApplication, DBUS_TYPE_STRING,
          &kReason, DBUS_TYPE_INVALID);
    }
    if (!appended) return false;
    auto reply = Call(session.get(), message.get());
    if (!reply || !dbus_message_get_args(reply.get(), nullptr, DBUS_TYPE_UINT32,
                                        &cookie, DBUS_TYPE_INVALID))
      return false;
    gnome = use_gnome;
    desktop_inhibited = true;
    return true;
  }

  void Start() {
    const bool wayland = IsWaylandSession();
    if (!wayland) WakeX11Display();
    if (!dbus_threads_init_default()) {
      LOG_WARN("Cannot initialize D-Bus for screen sharing power management");
      return;
    }
    // These session APIs work without an SDL window, including native Wayland
    // and a Slint window hidden in the tray. GNOME's API inhibits both kinds of
    // idle sleep; other desktops use ScreenSaver plus logind below.
    session = OpenBus(DBUS_BUS_SESSION);
    if (wayland && session && !WakeWaylandDisplay(session.get()))
      LOG_WARN("The Wayland desktop did not accept the display wake request");
    if (session && InhibitDesktop(true)) return;
    if (!session || !InhibitDesktop(false))
      LOG_WARN("Cannot inhibit desktop idle while sharing the screen");

    auto system_bus = OpenBus(DBUS_BUS_SYSTEM);
    if (!system_bus) return;
    BusMessage message(dbus_message_new_method_call(
                           "org.freedesktop.login1", "/org/freedesktop/login1",
                           "org.freedesktop.login1.Manager", "Inhibit"),
                       dbus_message_unref);
    const char* what = "sleep:idle";
    const char* mode = "block";
    if (!message || !dbus_message_append_args(
                        message.get(), DBUS_TYPE_STRING, &what,
                        DBUS_TYPE_STRING, &kApplication, DBUS_TYPE_STRING,
                        &kReason, DBUS_TYPE_STRING, &mode, DBUS_TYPE_INVALID)) {
      LOG_WARN("Cannot create system sleep inhibition request");
      return;
    }
    auto reply = Call(system_bus.get(), message.get());
    // get_args duplicates the returned fd with CLOEXEC. Holding this fd keeps
    // the inhibitor alive independently of the reply or D-Bus connection.
    if (!reply || !dbus_message_get_args(reply.get(), nullptr, DBUS_TYPE_UNIX_FD,
                                        &sleep_fd, DBUS_TYPE_INVALID))
      LOG_WARN("Cannot inhibit system sleep while sharing the screen");
  }

  void Stop() {
    if (sleep_fd >= 0) {
      close(sleep_fd);
      sleep_fd = -1;
    }
    if (session && desktop_inhibited &&
        dbus_connection_get_is_connected(session.get())) {
      const char* service = gnome ? "org.gnome.SessionManager"
                                  : "org.freedesktop.ScreenSaver";
      const char* path = gnome ? "/org/gnome/SessionManager"
                              : "/org/freedesktop/ScreenSaver";
      BusMessage message(dbus_message_new_method_call(
                             service, path, service,
                             gnome ? "Uninhibit" : "UnInhibit"),
                         dbus_message_unref);
      if (message && dbus_message_append_args(
                         message.get(), DBUS_TYPE_UINT32, &cookie,
                         DBUS_TYPE_INVALID)) {
        dbus_message_set_no_reply(message.get(), true);
        dbus_connection_send(session.get(), message.get(), nullptr);
        dbus_connection_flush(session.get());
      }
    }
    // A private connection also revokes the desktop inhibitor if UnInhibit
    // could not be sent. Nothing is retained by unrelated D-Bus clients.
    session.reset();
    desktop_inhibited = false;
    gnome = false;
    cookie = 0;
  }
#else
  void Start() {
    if (!SDL_DisableScreenSaver())
      LOG_WARN("Cannot prevent display idle sleep: {}", SDL_GetError());
  }
  void Stop() { SDL_EnableScreenSaver(); }
#endif
};

ScreenSharingPower::ScreenSharingPower() : impl_(std::make_unique<Impl>()) {}

ScreenSharingPower::~ScreenSharingPower() { SetSharing(false); }

void ScreenSharingPower::SetSharing(bool sharing) {
  if (sharing_ == sharing) return;
  sharing_ = sharing;
  if (sharing) {
    impl_->Start();
    LOG_INFO("Requested display and system idle-sleep inhibition for screen sharing");
  } else {
    impl_->Stop();
    LOG_INFO("Released screen sharing power inhibitors");
  }
}

}  // namespace crossdesk
