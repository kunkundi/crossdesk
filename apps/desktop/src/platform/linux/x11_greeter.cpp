#include "platform/linux/x11_greeter.h"

#include "platform/linux/headless/desktop_session_selection.h"
#if CROSSDESK_HAS_UPDATER
#include "updater/update_platform.h"
#endif

#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <iostream>

namespace crossdesk {
namespace {

bool Updating() {
#if CROSSDESK_HAS_UPDATER
  try {
    return updater::MaintenanceActive(updater::ExecutablePath());
  } catch (const std::exception&) {
    return true;
  }
#else
  return false;
#endif
}

std::string Property(int (*read)(const char*, char**),
                     const std::string& session) {
  char* value = nullptr;
  if (read(session.c_str(), &value) < 0 || !value) return {};
  std::string result(value);
  std::free(value);
  return result;
}

std::string ActiveSession(uid_t expected = getuid()) {
  uid_t owner;
  char* id = nullptr;
  if (sd_seat_get_active("seat0", &id, &owner) < 0 || !id) return {};
  std::string result = owner == expected ? id : "";
  std::free(id);
  return result;
}

std::string GreeterDisplay(const std::string& session, uid_t expected = getuid()) {
  uid_t uid;
  if (session.empty() || sd_session_get_uid(session.c_str(), &uid) < 0 ||
      uid != expected || Property(sd_session_get_seat, session) != "seat0" ||
      sd_session_is_remote(session.c_str()) != 0 ||
      Property(sd_session_get_class, session) != "greeter" ||
      Property(sd_session_get_type, session) != "x11" ||
      Property(sd_session_get_state, session) != "active")
    return {};
  const auto display = NormalizeDesktopDisplay(Property(sd_session_get_display, session));
  if (display.size() < 2 || display.front() != ':' ||
      display.find_first_not_of("0123456789", 1) != std::string::npos)
    return {};
  return display;
}

// Use only the display manager account's own Xlib authorization. Greeters
// need not run an EWMH window manager, so the desktop probe doesn't apply.
bool CanControlDisplay(const std::string& display) {
  Display* connection = XOpenDisplay(display.c_str());
  if (!connection) return false;
  int event, error, major, minor;
  const bool supported =
      XTestQueryExtension(connection, &event, &error, &major, &minor);
  XCloseDisplay(connection);
  return supported;
}

bool PrepareDisplay(const std::string& display) {
  if (std::getenv("XAUTHORITY")) return CanControlDisplay(display);
  if (CanControlDisplay(display)) return true;
  const std::string gdm =
      "/run/user/" + std::to_string(getuid()) + "/gdm/Xauthority";
  for (const char* file : {gdm.c_str(), "/run/lightdm/lightdm/xauthority"}) {
    struct stat info{};
    if (lstat(file, &info) != 0 || !S_ISREG(info.st_mode) || info.st_uid != getuid() ||
        access(file, R_OK) != 0 || setenv("XAUTHORITY", file, 1) != 0)
      continue;
    if (CanControlDisplay(display)) return true;
    unsetenv("XAUTHORITY");
  }
  return false;
}

}  // namespace

bool X11Greeter::AuthorizedPeer(int socket, const std::string& session) {
  // Only the system manager's greeter host may request the bound user's
  // profile. Another process running as the display manager is insufficient.
  ucred peer{};
  socklen_t size = sizeof(peer);
  if (getuid() == 0 || geteuid() != getuid() ||
      getsockopt(socket, SOL_SOCKET, SO_PEERCRED, &peer, &size) < 0 ||
      size != sizeof(peer) || peer.pid <= 0 || !peer.uid || peer.uid == getuid())
    return false;
  char* unit = nullptr;
  if (sd_pid_get_unit(peer.pid, &unit) < 0 || !unit) return false;
  std::string name(unit);
  std::free(unit);
  const auto active = ActiveSession(peer.uid);
  return name.starts_with("crossdesk-x11-login@") && name.ends_with(".service") &&
         (session.empty() || session == active) && !GreeterDisplay(active, peer.uid).empty();
}

bool X11Greeter::Wait() {
  if (getuid() == 0 || geteuid() != getuid() || !XInitThreads()) {
    std::cerr << "Run the X11 login host as the non-root greeter account.\n";
    return false;
  }
  sd_login_monitor* raw = nullptr;
  if (sd_login_monitor_new(nullptr, &raw) < 0) return false;
  monitor_.reset(raw);
  pollfd event{sd_login_monitor_get_fd(raw), POLLIN, 0};
  if (event.fd < 0) return false;
  std::cerr << "Waiting for this account's active X11 greeter on seat0.\n";
  bool reported = false;
  // A waiting service must leave the executable available to the updater.
  while (!Updating()) {
    const auto session = ActiveSession();
    const auto display = GreeterDisplay(session);
    if (!display.empty()) {
      if (PrepareDisplay(display)) {
        session_ = session;
        display_ = display;
        return setenv("DISPLAY", display.c_str(), 1) == 0 &&
               setenv("XDG_SESSION_TYPE", "x11", 1) == 0 &&
               unsetenv("WAYLAND_DISPLAY") == 0 && unsetenv("WAYLAND_SOCKET") == 0 &&
               Active();
      }
      if (!reported) {
        std::cerr << "Waiting for X11 authorization and XTEST on " << display << ".\n";
        reported = true;
      }
    }
    // The X server and authorization can become ready after logind's event.
    const int result = poll(&event, 1, 2000);
    if (result < 0 && errno == EINTR) continue;
    if (result < 0 || (event.revents & (POLLERR | POLLHUP | POLLNVAL))) return false;
    if (result > 0 && sd_login_monitor_flush(raw) < 0) return false;
  }
  return false;
}

bool X11Greeter::Active() const {
  // Capture, input and the host loop share this guard. Avoid opening several
  // logind state files on every frame and mouse motion. A lost monitor, a
  // failed recheck or any change of session permanently revokes this host.
  std::lock_guard lock(mutex_);
  if (revoked_ || !monitor_ || session_.empty()) return false;
  const auto now = std::chrono::steady_clock::now();
  pollfd event{sd_login_monitor_get_fd(monitor_.get()), POLLIN, 0};
  if (event.fd < 0) {
    revoked_ = true;
    return false;
  }
  const int result = poll(&event, 1, 0);
  if (result == 0 && now < recheck_) return true;
  recheck_ = now + std::chrono::seconds(1);
  revoked_ = result < 0 || (event.revents & (POLLERR | POLLHUP | POLLNVAL)) ||
             sd_login_monitor_flush(monitor_.get()) < 0 ||
             ActiveSession() != session_ || GreeterDisplay(session_) != display_ || Updating();
  return !revoked_;
}

}  // namespace crossdesk
