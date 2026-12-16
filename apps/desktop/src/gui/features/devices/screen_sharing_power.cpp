#include "features/devices/screen_sharing_power.h"

#include <chrono>

#include "rd_log.h"

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <IOKit/ps/IOPowerSources.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#elif defined(__linux__) && !defined(__OHOS__)
#include <SDL3/SDL_power.h>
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
namespace {

bool OnExternalPower() {
#ifdef _WIN32
  SYSTEM_POWER_STATUS status{};
  return GetSystemPowerStatus(&status) && status.ACLineStatus == 1;
#elif defined(__APPLE__)
  auto info = IOPSCopyPowerSourcesInfo();
  if (!info) return false;
  const auto source = IOPSGetProvidingPowerSourceType(info);
  const bool plugged_in = source && CFEqual(source, CFSTR(kIOPMACPowerKey));
  CFRelease(info);
  return plugged_in;
#elif defined(__linux__) && !defined(__OHOS__)
  const auto state = SDL_GetPowerInfo(nullptr, nullptr);
  return state == SDL_POWERSTATE_NO_BATTERY || state == SDL_POWERSTATE_CHARGING ||
         state == SDL_POWERSTATE_CHARGED;
#else
  return false;
#endif
}

#if defined(__linux__) && !defined(__OHOS__)

constexpr const char* kApplication = "CrossDesk";
constexpr const char* kSystemReason = "Keeping the computer available for remote access";
constexpr const char* kDisplayReason = "Sharing the desktop with a remote controller";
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

struct DesktopInhibitor {
  enum class Target { suspend, idle, screen_saver };

  BusConnection session;
  dbus_uint32_t cookie = 0;
  bool desktop_inhibited = false;
  bool gnome = false;

  bool Inhibit(Target target) {
    if (!session) return false;
    const bool use_gnome = target != Target::screen_saver;
    const char* reason = target == Target::suspend ? kSystemReason : kDisplayReason;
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
      const dbus_uint32_t flags = target == Target::suspend ? 4 : 8;
      appended = dbus_message_append_args(
          message.get(), DBUS_TYPE_STRING, &kApplication, DBUS_TYPE_UINT32,
          &window, DBUS_TYPE_STRING, &reason, DBUS_TYPE_UINT32, &flags,
          DBUS_TYPE_INVALID);
    } else {
      appended = dbus_message_append_args(
          message.get(), DBUS_TYPE_STRING, &kApplication, DBUS_TYPE_STRING,
          &reason, DBUS_TYPE_INVALID);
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

  void Release() {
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
};
#endif

}  // namespace

struct ScreenSharingPower::Impl {
  using Clock = std::chrono::steady_clock;
  Clock::time_point next_source_check{};
  Clock::time_point retry_system_at{};
  bool plugged_in = false;
  bool system_active = false;
  bool sharing = false;
  bool display_active = false;

  bool KeepAwakeOnAC() {
    const auto now = Clock::now();
    if (now >= next_source_check) {
      plugged_in = OnExternalPower();
      next_source_check = now + std::chrono::seconds(5);
    }
    return plugged_in;
  }

#ifdef _WIN32
  HANDLE system = INVALID_HANDLE_VALUE;
  HANDLE display = INVALID_HANDLE_VALUE;

  static HANDLE Request(POWER_REQUEST_TYPE type, wchar_t* reason_text) {
    REASON_CONTEXT reason{};
    reason.Version = POWER_REQUEST_CONTEXT_VERSION;
    reason.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
    reason.Reason.SimpleReasonString = reason_text;
    HANDLE request = PowerCreateRequest(&reason);
    if (request == INVALID_HANDLE_VALUE) {
      LOG_WARN("Cannot create power request: {}", GetLastError());
    } else if (!PowerSetRequest(request, type)) {
      LOG_WARN("Cannot set power request {}: {}", static_cast<int>(type), GetLastError());
      CloseHandle(request);
      return INVALID_HANDLE_VALUE;
    }
    return request;
  }

  static void Clear(HANDLE& request, POWER_REQUEST_TYPE type) {
    if (request == INVALID_HANDLE_VALUE) return;
    PowerClearRequest(request, type);
    CloseHandle(request);
    request = INVALID_HANDLE_VALUE;
  }

  bool StartSystem() {
    wchar_t reason[] = L"CrossDesk is available for remote access";
    system = Request(PowerRequestSystemRequired, reason);
    return system != INVALID_HANDLE_VALUE;
  }

  void StopSystem() { Clear(system, PowerRequestSystemRequired); }

  void StartDisplay() {
    if (!SetThreadExecutionState(ES_DISPLAY_REQUIRED))
      LOG_WARN("Cannot wake the display for screen sharing");
    wchar_t reason[] = L"CrossDesk is sharing the desktop";
    display = Request(PowerRequestDisplayRequired, reason);
  }

  void StopDisplay() { Clear(display, PowerRequestDisplayRequired); }
#elif defined(__APPLE__)
  IOPMAssertionID display = kIOPMNullAssertionID;
  IOPMAssertionID system = kIOPMNullAssertionID;
  IOPMAssertionID user_activity = kIOPMNullAssertionID;

  bool StartSystem() {
    const auto result = IOPMAssertionCreateWithName(
        kIOPMAssertionTypePreventUserIdleSystemSleep, kIOPMAssertionLevelOn,
        CFSTR("CrossDesk is available for remote access"), &system);
    if (result != kIOReturnSuccess)
      LOG_WARN("Cannot prevent system idle sleep: {}", result);
    return result == kIOReturnSuccess;
  }

  void StopSystem() {
    IOPMAssertionRelease(system);
    system = kIOPMNullAssertionID;
  }

  void StartDisplay() {
    auto result = IOPMAssertionCreateWithName(
        kIOPMAssertionTypePreventUserIdleDisplaySleep, kIOPMAssertionLevelOn,
        CFSTR("CrossDesk is sharing the desktop"), &display);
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

  void StopDisplay() {
    if (user_activity != kIOPMNullAssertionID)
      IOPMAssertionRelease(user_activity);
    if (display != kIOPMNullAssertionID) IOPMAssertionRelease(display);
    user_activity = display = kIOPMNullAssertionID;
  }
#elif defined(__linux__) && !defined(__OHOS__)
  DesktopInhibitor system;
  DesktopInhibitor display;
  int sleep_fd = -1;

  bool StartSystem() {
    if (!dbus_threads_init_default()) return false;
    // Only inhibit suspend here. Inhibiting GNOME idle or ScreenSaver as
    // well would keep the monitor on even without a controller.
    system.session = OpenBus(DBUS_BUS_SESSION);
    if (system.Inhibit(DesktopInhibitor::Target::suspend)) return true;
    system.session.reset();

    auto system_bus = OpenBus(DBUS_BUS_SYSTEM);
    if (!system_bus) return false;
    BusMessage message(dbus_message_new_method_call(
                           "org.freedesktop.login1", "/org/freedesktop/login1",
                           "org.freedesktop.login1.Manager", "Inhibit"),
                       dbus_message_unref);
    const char* what = "sleep:idle";
    const char* mode = "block";
    if (!message || !dbus_message_append_args(
                        message.get(), DBUS_TYPE_STRING, &what,
                        DBUS_TYPE_STRING, &kApplication, DBUS_TYPE_STRING,
                        &kSystemReason, DBUS_TYPE_STRING, &mode, DBUS_TYPE_INVALID)) {
      LOG_WARN("Cannot create system sleep inhibition request");
      return false;
    }
    auto reply = Call(system_bus.get(), message.get());
    // get_args duplicates the returned fd with CLOEXEC. Holding this fd keeps
    // the inhibitor alive independently of the reply or D-Bus connection.
    return reply && dbus_message_get_args(reply.get(), nullptr, DBUS_TYPE_UNIX_FD,
                                          &sleep_fd, DBUS_TYPE_INVALID);
  }

  void StopSystem() {
    system.Release();
    if (sleep_fd >= 0) {
      close(sleep_fd);
      sleep_fd = -1;
    }
  }

  void StartDisplay() {
    const bool wayland = IsWaylandSession();
    if (!wayland) WakeX11Display();
    if (!dbus_threads_init_default()) {
      LOG_WARN("Cannot initialize D-Bus for screen sharing power management");
      return;
    }
    display.session = OpenBus(DBUS_BUS_SESSION);
    if (wayland && display.session && !WakeWaylandDisplay(display.session.get()))
      LOG_WARN("The Wayland desktop did not accept the display wake request");
    if (!display.Inhibit(DesktopInhibitor::Target::idle) &&
        !display.Inhibit(DesktopInhibitor::Target::screen_saver))
      LOG_WARN("Cannot inhibit desktop idle while sharing the screen");
  }

  void StopDisplay() { display.Release(); }
#else
  bool StartSystem() { return true; }
  void StopSystem() {}
  void StartDisplay() {
    if (!SDL_DisableScreenSaver())
      LOG_WARN("Cannot prevent display idle sleep: {}", SDL_GetError());
  }
  void StopDisplay() { SDL_EnableScreenSaver(); }
#endif

  void Release() {
    if (display_active) StopDisplay();
    if (system_active) {
      StopSystem();
      LOG_INFO("Released system idle-sleep inhibitor");
    }
    sharing = display_active = system_active = false;
    retry_system_at = {};
  }
};

ScreenSharingPower::ScreenSharingPower() : impl_(std::make_unique<Impl>()) {}

ScreenSharingPower::~ScreenSharingPower() { Reset(); }

void ScreenSharingPower::Reset() {
  impl_->Release();
  impl_->next_source_check = {};
}

void ScreenSharingPower::Update(bool sharing, KeepAwakeMode mode, bool defer_display) {
  // A new connection always takes precedence over the idle policy. Check AC
  // again on disconnect, even if the last cached reading is still fresh.
  if (sharing || mode != KeepAwakeMode::ac) impl_->next_source_check = {};
  const bool need_system = sharing || mode == KeepAwakeMode::always ||
                           (mode == KeepAwakeMode::ac && impl_->KeepAwakeOnAC());
  if (!need_system) {
    impl_->Release();
    return;
  }
  if (!impl_->system_active && ((sharing && !impl_->sharing) ||
                                Impl::Clock::now() >= impl_->retry_system_at)) {
    impl_->system_active = impl_->StartSystem();
    if (impl_->system_active) {
      LOG_INFO("Inhibited system idle sleep for remote access");
    } else {
      LOG_WARN("Cannot inhibit system sleep, retrying in 30 seconds");
      impl_->retry_system_at = Impl::Clock::now() + std::chrono::seconds(30);
    }
  }
  impl_->sharing = sharing;
  const bool need_display = sharing && !defer_display;
  if (need_display == impl_->display_active) return;
  impl_->display_active = need_display;
  if (need_display) {
    impl_->StartDisplay();
  } else {
    impl_->StopDisplay();
  }
}

}  // namespace crossdesk
