/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-03
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "privacy_display_off.h"

#include <crt_externs.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <libproc.h>
#include <poll.h>
#include <spawn.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <utility>
#include <vector>

#include "../virtual_display/headless_display.h"
#include "rd_log.h"

namespace crossdesk {
namespace {
constexpr int kGuardSocket = 3;

bool OnlineDisplays(std::vector<CGDirectDisplayID>& displays) {
  // One call prevents a newly connected mirror from being truncated between
  // count and enumeration. A full buffer is inconclusive.
  displays.resize(128);
  uint32_t count = 0;
  if (CGGetOnlineDisplayList(displays.size(), displays.data(), &count) != kCGErrorSuccess ||
      count == 0 || count == displays.size()) return false;
  displays.resize(count);
  return true;
}

bool EnabledDisplay(CGDirectDisplayID id) {
  return CGDisplayIsOnline(id) == 1 && (CGDisplayIsActive(id) == 1 ||
      CGDisplayIsInMirrorSet(id) == 1 || CGDisplayIsAsleep(id) == 1);
}

bool GetEnabledDisplays(std::vector<CGDirectDisplayID>& displays,
                        CGDirectDisplayID exclude = kCGNullDirectDisplay) {
  if (!OnlineDisplays(displays)) return false;
  displays.erase(std::remove_if(displays.begin(), displays.end(), [exclude](auto id) {
    return id == exclude || !EnabledDisplay(id);
  }), displays.end());
  return true;
}

CGError SetDisplaysEnabled(const std::vector<CGDirectDisplayID>& displays,
                           bool enabled, CGConfigureOption scope) {
  if (displays.empty()) return kCGErrorSuccess;
  using SetEnabled = CGError (*)(CGDisplayConfigRef, CGDirectDisplayID, bool);
  static const auto set_enabled = reinterpret_cast<SetEnabled>(
      dlsym(RTLD_DEFAULT, "CGSConfigureDisplayEnabled"));
  if (!set_enabled) return kCGErrorNotImplemented;
  CGDisplayConfigRef config = nullptr;
  auto result = CGBeginDisplayConfiguration(&config);
  if (result != kCGErrorSuccess) return result;
  for (auto id : displays) {
    result = set_enabled(config, id, enabled);
    if (result != kCGErrorSuccess) {
      CGCancelDisplayConfiguration(config);
      return result;
    }
  }
  return CGCompleteDisplayConfiguration(config, scope);
}

void RestoreDisplays(const std::vector<CGDirectDisplayID>& displays) {
  const auto result = SetDisplaysEnabled(displays, true, kCGConfigureForSession);
  if (result == kCGErrorSuccess) return;
  // If a monitor was unplugged, recover the remaining outputs individually.
  for (auto id : displays) {
    const auto retry = SetDisplaysEnabled({id}, true, kCGConfigureForSession);
    if (retry != kCGErrorSuccess)
      LOG_WARN("Could not restore macOS display {} after privacy: {}", id, static_cast<int>(retry));
  }
}

bool Isolated(CGDirectDisplayID target) {
  std::vector<CGDirectDisplayID> displays;
  if (!target || !OnlineDisplays(displays) || CGDisplayIsActive(target) != 1 ||
      CGDisplayIsInMirrorSet(target) != 0) return false;
  const auto session = CGSessionCopyCurrentDictionary();
  if (!session) return false;
  const bool on_console = CFDictionaryGetValue(session, kCGSessionOnConsoleKey) == kCFBooleanTrue;
  CFRelease(session);
  if (!on_console) return false;
  for (auto id : displays) {
    if (id != target && (CGDisplayIsActive(id) || CGDisplayIsInMirrorSet(id))) return false;
  }
  return true;
}

// Either a normal socket close or the original owner's death ends privacy.
// A forked child can retain the socket after the GUI has crashed.
int WatchGuardOwner() {
  const auto owner = getppid();
  if (owner <= 1) return -1;
  const int events = kqueue();
  if (events < 0) return -1;
  struct kevent changes[2]{};
  EV_SET(&changes[0], owner, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, nullptr);
  EV_SET(&changes[1], kGuardSocket, EVFILT_READ, EV_ADD, 0, 0, nullptr);
  if (kevent(events, changes, 2, nullptr, 0, nullptr) < 0 || getppid() != owner) {
    close(events);
    return -1;
  }
  return events;
}

bool GuardReleased(int events, const timespec* timeout) {
  struct kevent event{};
  int count;
  do {
    count = kevent(events, nullptr, 0, &event, 1, timeout);
  } while (count < 0 && errno == EINTR);
  return count != 0;
}

// WindowServer publishes virtual targets and applies topology asynchronously.
template <class Predicate>
bool AwaitDisplay(int events, Predicate ready) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  const timespec no_wait{};
  while (!GuardReleased(events, &no_wait)) {
    if (ready()) return true;
    if (std::chrono::steady_clock::now() >= deadline) break;
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.025, false);
  }
  return false;
}
}  // namespace

// EOF also covers a crash of the GUI. Explicitly re-enable the outputs before
// releasing the virtual screen: app-scoped rollback can leave a panel offline.
int RunMacPrivacyDisplayGuard() {
  int kind = 0;
  socklen_t size = sizeof(kind);
  if (getsockopt(kGuardSocket, SOL_SOCKET, SO_TYPE, &kind, &size) || kind != SOCK_STREAM)
    return 1;
  int no_sigpipe = 1;
  if (setsockopt(kGuardSocket, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof(no_sigpipe))) return 1;
  const int events = WatchGuardOwner();
  if (events < 0) return 1;
  CGDirectDisplayID target = 0;
  CFTypeRef owned_display = CreateMacPrivacyVirtualDisplay(target);
  if (!owned_display) {
    close(events);
    return 1;
  }
  std::vector<CGDirectDisplayID> displays;
  if (AwaitDisplay(events, [&] { return CGDisplayIsOnline(target) == 1; }) &&
      GetEnabledDisplays(displays, target) &&
      SetDisplaysEnabled(displays, false, kCGConfigureForAppOnly) == kCGErrorSuccess) {
    if (AwaitDisplay(events, [&] { return Isolated(target); }) &&
        write(kGuardSocket, &target, sizeof(target)) == sizeof(target))
      GuardReleased(events, nullptr);
    RestoreDisplays(displays);
  }
  CFRelease(owned_display);
  close(events);
  return 0;
}

MacPrivacyDisplayOff::~MacPrivacyDisplayOff() { Stop(); }

bool MacPrivacyDisplayOff::Start(std::string& error) {
  // The parent can repair the outputs even if the guard dies during setup.
  std::vector<CGDirectDisplayID> displays;
  if (!GetEnabledDisplays(displays)) {
    error = "Cannot enumerate macOS displays before privacy";
    return false;
  }
  char executable[PROC_PIDPATHINFO_MAXSIZE]{};
  int sockets[2];
  if (!proc_pidpath(getpid(), executable, sizeof(executable)) ||
      socketpair(AF_UNIX, SOCK_STREAM, 0, sockets)) {
    error = "Cannot prepare macOS display guard";
    return false;
  }
  if (fcntl(sockets[0], F_SETFD, FD_CLOEXEC) < 0 ||
      fcntl(sockets[1], F_SETFD, FD_CLOEXEC) < 0) {
    close(sockets[0]);
    close(sockets[1]);
    error = "Cannot isolate the macOS display guard socket";
    return false;
  }
  posix_spawn_file_actions_t actions;
  posix_spawnattr_t attributes;
  int result = posix_spawn_file_actions_init(&actions);
  if (!result) {
    result = posix_spawnattr_init(&attributes);
    if (!result) {
      result = posix_spawnattr_setpgroup(&attributes, 0);
      if (!result) result = posix_spawnattr_setflags(
          &attributes, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETPGROUP);
      if (!result) result = posix_spawn_file_actions_adddup2(&actions, sockets[1], kGuardSocket);
      char flag[] = "--mac-privacy-display-guard";
      char* args[] = {executable, flag, nullptr};
      if (!result) result = posix_spawn(&child_, executable, &actions, &attributes, args, *_NSGetEnviron());
      posix_spawnattr_destroy(&attributes);
    }
    posix_spawn_file_actions_destroy(&actions);
  }
  close(sockets[1]);
  if (!result) previous_displays_ = std::move(displays);
  socket_ = sockets[0];
  pollfd channel{socket_, POLLIN, 0};
  if (result || poll(&channel, 1, 6000) <= 0 ||
      recv(socket_, &target_, sizeof(target_), MSG_WAITALL) != sizeof(target_) || !Healthy()) {
    error = "macOS could not isolate the desktop on a virtual display";
    Stop();
    return false;
  }
  return true;
}

bool MacPrivacyDisplayOff::Healthy() const {
  pollfd channel{socket_, POLLIN, 0};
  return socket_ >= 0 && poll(&channel, 1, 0) == 0 && Isolated(target_);
}

void MacPrivacyDisplayOff::Stop() {
  if (socket_ >= 0) {
    shutdown(socket_, SHUT_RDWR);
    close(socket_);
    socket_ = -1;
  }
  if (child_ > 0) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    while (true) {
      const auto result = waitpid(child_, nullptr, WNOHANG);
      if (result == child_ || (result < 0 && errno != EINTR)) break;
      if (std::chrono::steady_clock::now() >= deadline) {
        kill(child_, SIGKILL);
        while (waitpid(child_, nullptr, 0) < 0 && errno == EINTR) {}
        break;
      }
      usleep(10000);
    }
    child_ = -1;
  }
  previous_displays_.erase(std::remove_if(previous_displays_.begin(), previous_displays_.end(),
                                          EnabledDisplay), previous_displays_.end());
  RestoreDisplays(previous_displays_);
  previous_displays_.clear();
  target_ = 0;
}
}  // namespace crossdesk
