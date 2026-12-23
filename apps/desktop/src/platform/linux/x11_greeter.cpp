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

std::string SessionDisplay(const std::string& session, uid_t expected, bool desktop) {
  uid_t uid;
  if (session.empty() || sd_session_get_uid(session.c_str(), &uid) < 0 ||
      uid != expected || Property(sd_session_get_seat, session) != "seat0" ||
      sd_session_is_remote(session.c_str()) != 0 ||
      Property(sd_session_get_class, session) != (desktop ? "user" : "greeter") ||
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

// The greeter connects to systemd's socket. The accepted end sees the
// greeter service. The desktop and the profile service share a non-root UID.
bool ReadPeer(int socket, X11Greeter::Peer expected, ucred& peer) {
  using Peer = X11Greeter::Peer;
  socklen_t size = sizeof(peer);
  if (getsockopt(socket, SOL_SOCKET, SO_PEERCRED, &peer, &size) ||
      size != sizeof(peer) || peer.pid <= 0) return false;
  if (expected == Peer::ServiceManager) return peer.pid == 1 && peer.uid == 0;
  if (!peer.uid) return false;
  if (expected == Peer::Desktop) return peer.uid == getuid();
  if (expected == Peer::Greeter) {
    if (!getuid() || geteuid() != getuid() || peer.uid == getuid()) return false;
  } else if (expected != Peer::Profile || peer.uid != getuid()) {
    return false;
  }
  char* unit = nullptr;
  if (sd_pid_get_unit(peer.pid, &unit) < 0 || !unit) return false;
  const std::string name(unit);
  std::free(unit);
  const auto prefix = expected == Peer::Greeter ? "crossdesk-x11-login@" : "crossdesk-x11-profile@";
  return name.starts_with(prefix) && name.ends_with(".service");
}

}  // namespace

bool X11Greeter::AuthorizedPeer(int socket, Peer expected) {
  ucred peer{};
  if (!ReadPeer(socket, expected, peer)) return false;
  return expected != Peer::Greeter || !SessionDisplay(ActiveSession(peer.uid), peer.uid, false).empty();
}

bool X11Greeter::Bind(uid_t uid, bool desktop, const std::string& session) {
  if (!uid || session.empty() || ActiveSession(uid) != session) return false;
  const auto display = SessionDisplay(session, uid, desktop);
  if (display.empty()) return false;
  sd_login_monitor* raw = nullptr;
  if (sd_login_monitor_new(nullptr, &raw) < 0) return false;
  {
    std::lock_guard lock(mutex_);
    monitor_.reset(raw);
    session_ = session;
    display_ = display;
    uid_ = uid;
    desktop_ = desktop;
    revoked_ = false;
    recheck_ = {};
  }
  return Active();
}

bool X11Greeter::BindAgent(int socket, bool desktop, const std::string& session) {
  ucred peer{};
  if (!ReadPeer(socket, desktop ? Peer::Desktop : Peer::Greeter, peer)) return false;
  // Graphical autostart units can run in the user's systemd manager
  // outside a session scope. If logind knows the peer's session it must
  // match the display reported by the agent.
  if (desktop) {
    char* raw = nullptr;
    const int result = sd_pid_get_session(peer.pid, &raw);
    const bool match = result == -ENODATA || (result >= 0 && raw && session == raw);
    std::free(raw);
    if (!match) return false;
  }
  return Bind(peer.uid, desktop, session);
}

bool X11Greeter::WaitForDesktop(int channel, std::chrono::steady_clock::time_point deadline) {
  const char* display = std::getenv("DISPLAY");
  const char* type = std::getenv("XDG_SESSION_TYPE");
  const char* id = std::getenv("XDG_SESSION_ID");
  const char* wayland = std::getenv("WAYLAND_DISPLAY");
  if (!display || (type && *type && std::string(type) != "x11") || (wayland && *wayland))
    return false;
  // Autostart may run while logind still reports "opening". Keep the
  // original channel until the service's handoff deadline, but never
  // attach to another session if this desktop disappears while waiting.
  std::string expected = id ? id : "";
  while (std::chrono::steady_clock::now() < deadline && !Updating()) {
    const auto active = ActiveSession();
    if (!active.empty()) {
      if (expected.empty()) expected = active;
      if (active != expected) return false;
      if (Bind(getuid(), true, active)) return display_ == NormalizeDesktopDisplay(display);
    }
    // The service cannot send data before the desktop sends its layout.
    // A hangup also wakes this thread immediately on local shutdown.
    pollfd event{channel, POLLIN, 0};
    const int ready = poll(&event, 1, 100);
    if (ready > 0 || (ready < 0 && errno != EINTR)) return false;
  }
  return false;
}

void X11Greeter::Revoke() {
  std::lock_guard lock(mutex_);
  revoked_ = true;
}

bool X11Greeter::CanWaitForDesktop() const {
  if (Updating()) return false;
  // During a VT handoff seat0 may briefly have no active session. Never
  // carry an existing controller across a different user or a new greeter.
  uid_t uid;
  char* raw = nullptr;
  if (sd_seat_get_active("seat0", &raw, &uid) < 0 || !raw) return true;
  const std::string id(raw);
  std::free(raw);
  // logind can publish the active seat before the session record exists.
  // Wait without devices in that interval. BindAgent still requires all
  // session properties to match before it shares any frames or input.
  if (id.empty() || (id == session_ && uid == uid_)) return true;
  uid_t owner;
  if (sd_session_get_uid(id.c_str(), &owner) < 0) return true;
  if (owner != getuid()) return false;
  const auto kind = Property(sd_session_get_class, id);
  const auto type = Property(sd_session_get_type, id);
  return (kind.empty() || kind == "user") && (type.empty() || type == "x11") &&
         sd_session_is_remote(id.c_str()) <= 0;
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
    const auto display = SessionDisplay(session, getuid(), false);
    if (!display.empty()) {
      if (PrepareDisplay(display)) {
        uid_ = getuid();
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
             ActiveSession(uid_) != session_ ||
             SessionDisplay(session_, uid_, desktop_) != display_ || Updating();
  return !revoked_;
}

}  // namespace crossdesk
