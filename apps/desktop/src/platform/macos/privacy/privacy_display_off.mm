/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-03
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "privacy_display_off.h"

#include <crt_externs.h>
#include <dlfcn.h>
#include <libproc.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <vector>

#include "../virtual_display/headless_display.h"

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
// WindowServer publishes virtual targets and applies topology asynchronously.
template <class Predicate>
bool AwaitDisplay(Predicate ready) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  pollfd channel{kGuardSocket, POLLIN, 0};
  while (poll(&channel, 1, 0) == 0) {
    if (ready()) return true;
    if (std::chrono::steady_clock::now() >= deadline) break;
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.025, false);
  }
  return false;
}
}  // namespace

// WindowServer rolls back app-scoped configuration when this process exits.
// EOF also covers a crash of the GUI. The helper owns the virtual display
// for exactly the same lifetime as the display configuration.
int RunMacPrivacyDisplayGuard() {
  int kind = 0;
  socklen_t size = sizeof(kind);
  if (getsockopt(kGuardSocket, SOL_SOCKET, SO_TYPE, &kind, &size) || kind != SOCK_STREAM)
    return 1;
  using SetEnabled = CGError (*)(CGDisplayConfigRef, CGDirectDisplayID, bool);
  auto set_enabled = reinterpret_cast<SetEnabled>(dlsym(RTLD_DEFAULT, "CGSConfigureDisplayEnabled"));
  if (!set_enabled) return 1;
  CGDirectDisplayID target = 0;
  CFTypeRef owned_display = CreateMacPrivacyVirtualDisplay(target);
  if (!owned_display) return 1;
  std::vector<CGDirectDisplayID> displays;
  CGDisplayConfigRef config = nullptr;
  bool ok = AwaitDisplay([&] { return CGDisplayIsOnline(target) == 1; }) && OnlineDisplays(displays) &&
            CGBeginDisplayConfiguration(&config) == kCGErrorSuccess;
  if (ok) {
    for (auto id : displays) {
      if (id == target) continue;
      if (set_enabled(config, id, false) != kCGErrorSuccess) { ok = false; break; }
    }
    if (ok) ok = CGCompleteDisplayConfiguration(config, kCGConfigureForAppOnly) == kCGErrorSuccess;
    else CGCancelDisplayConfiguration(config);
  }
  if (ok && AwaitDisplay([&] { return Isolated(target); }) && write(kGuardSocket, &target, sizeof(target)) == sizeof(target)) {
    pollfd channel{kGuardSocket, POLLIN, 0};
    while (poll(&channel, 1, -1) < 0 && errno == EINTR) {}
  }
  CFRelease(owned_display);
  return 0;
}

MacPrivacyDisplayOff::~MacPrivacyDisplayOff() { Stop(); }

bool MacPrivacyDisplayOff::Start(std::string& error) {
  char executable[PROC_PIDPATHINFO_MAXSIZE]{};
  int sockets[2];
  if (!proc_pidpath(getpid(), executable, sizeof(executable)) ||
      socketpair(AF_UNIX, SOCK_STREAM, 0, sockets)) {
    error = "Cannot prepare macOS display guard";
    return false;
  }
  posix_spawn_file_actions_t actions;
  posix_spawnattr_t attributes;
  int result = posix_spawn_file_actions_init(&actions);
  if (!result) {
    result = posix_spawnattr_init(&attributes);
    if (!result) {
      result = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT);
      if (!result) result = posix_spawn_file_actions_adddup2(&actions, sockets[1], kGuardSocket);
      char flag[] = "--mac-privacy-display-guard";
      char* args[] = {executable, flag, nullptr};
      if (!result) result = posix_spawn(&child_, executable, &actions, &attributes, args, *_NSGetEnviron());
      posix_spawnattr_destroy(&attributes);
    }
    posix_spawn_file_actions_destroy(&actions);
  }
  close(sockets[1]);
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
  if (socket_ >= 0) { close(socket_); socket_ = -1; }
  if (child_ > 0) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (true) {
      const auto result = waitpid(child_, nullptr, WNOHANG);
      if (result == child_ || (result < 0 && errno != EINTR)) break;
      if (std::chrono::steady_clock::now() >= deadline) {
        // WindowServer also rolls back app-scoped changes on forced exit.
        kill(child_, SIGKILL);
        while (waitpid(child_, nullptr, 0) < 0 && errno == EINTR) {}
        break;
      }
      usleep(10000);
    }
    child_ = -1;
  }
  target_ = 0;
}
}  // namespace crossdesk
