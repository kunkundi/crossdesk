/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-03
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "privacy_display_off.h"

#import <AppKit/AppKit.h>

#include <IOKit/IOKitLib.h>
#include <IOKit/pwr_mgt/IOPM.h>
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
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "../virtual_display/headless_display.h"
#include "rd_log.h"

namespace crossdesk {
namespace {
constexpr int kGuardSocket = 3;
using Clock = std::chrono::steady_clock;
constexpr auto kSetupTimeout = std::chrono::seconds(10);
constexpr auto kRestoreInterval = std::chrono::milliseconds(500);
constexpr auto kTopologyGrace = std::chrono::seconds(6);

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

bool GetEnabledDisplays(std::vector<MacPrivacyOutput>& displays,
                        CGDirectDisplayID exclude = kCGNullDirectDisplay) {
  std::vector<CGDirectDisplayID> online;
  if (!OnlineDisplays(online)) return false;
  for (auto id : online) {
    if (id == exclude || CGDisplayIsOnline(id) != 1 ||
        (MacHeadlessDisplay::IsExtension(id) && !CGDisplayIsInMirrorSet(id))) continue;
    const bool asleep = CGDisplayIsAsleep(id) == 1;
    if (asleep || CGDisplayIsActive(id) == 1 || CGDisplayIsInMirrorSet(id) == 1)
      displays.push_back({id, CGDisplayIsBuiltin(id) == 1, asleep, CGDisplayBounds(id).origin});
  }
  return true;
}

bool LidClosed() {
  const auto root = IOServiceGetMatchingService(kIOMainPortDefault,
                                                IOServiceMatching("IOPMrootDomain"));
  if (!root) return false;
  CFTypeRef closed = IORegistryEntryCreateCFProperty(root, CFSTR(kAppleClamshellStateKey),
                                                      kCFAllocatorDefault, 0);
  IOObjectRelease(root);
  const bool result = closed == kCFBooleanTrue;
  if (closed) CFRelease(closed);
  return result;
}

void RemoveRestoredDisplays(std::vector<MacPrivacyOutput>& displays, bool check_detached = false) {
  std::vector<CGDirectDisplayID> online;
  const bool known_topology = check_detached && OnlineDisplays(online);
  displays.erase(std::remove_if(displays.begin(), displays.end(), [&](const auto& display) {
    if (CGDisplayIsOnline(display.id) == 1 &&
        (CGDisplayIsActive(display.id) == 1 || CGDisplayIsInMirrorSet(display.id) == 1 ||
         (display.was_asleep && CGDisplayIsAsleep(display.id) == 1))) return true;
    if (!known_topology) return false;
    // Disabling a panel can temporarily remove its ID from the online list.
    // A built-in panel cannot have been unplugged, even if its ID is absent.
    if (display.built_in) return LidClosed();
    return std::find(online.begin(), online.end(), display.id) == online.end();
  }), displays.end());
}

CGError SetDisplaysEnabled(const std::vector<MacPrivacyOutput>& displays,
                           bool enabled, CGConfigureOption scope,
                           CGDirectDisplayID promote = 0) {
  if (displays.empty() && !promote) return kCGErrorSuccess;
  using SetEnabled = CGError (*)(CGDisplayConfigRef, CGDirectDisplayID, bool);
  static const auto set_enabled = reinterpret_cast<SetEnabled>(
      dlsym(RTLD_DEFAULT, "CGSConfigureDisplayEnabled"));
  if (!set_enabled) return kCGErrorNotImplemented;
  CGDisplayConfigRef config = nullptr;
  auto result = CGBeginDisplayConfiguration(&config);
  if (result != kCGErrorSuccess) return result;
  for (const auto& display : displays) {
    result = set_enabled(config, display.id, enabled);
    if (enabled && result == kCGErrorSuccess && displays.size() > 1 &&
        !display.was_asleep && !CGDisplayIsInMirrorSet(display.id))
      CGConfigureDisplayOrigin(config, display.id, display.origin.x, display.origin.y);
    if (result != kCGErrorSuccess) {
      CGCancelDisplayConfiguration(config);
      return result;
    }
  }
  if (promote) {
    // Keep the extension to the right when WindowServer elects a new main
    // display. Moving the new primary alone can leave both at the origin.
    std::vector<CGDirectDisplayID> online;
    if (!OnlineDisplays(online)) result = kCGErrorFailure;
    for (auto id : online) {
      if (result != kCGErrorSuccess) break;
      if (!MacHeadlessDisplay::IsExtension(id) || CGDisplayIsActive(id) != 1) continue;
      result = CGConfigureDisplayOrigin(config, id, int(CGDisplayBounds(promote).size.width), 0);
    }
    if (result != kCGErrorSuccess || CGConfigureDisplayOrigin(config, promote, 0, 0) != kCGErrorSuccess) {
      CGCancelDisplayConfiguration(config);
      return kCGErrorFailure;
    }
  }
  return CGCompleteDisplayConfiguration(config, scope);
}

void RestoreDisplays(const std::vector<MacPrivacyOutput>& displays) {
  const auto result = SetDisplaysEnabled(displays, true, kCGConfigureForSession);
  if (result == kCGErrorSuccess) return;
  // If a monitor was unplugged, recover the remaining outputs individually.
  for (const auto& display : displays) {
    const auto retry = SetDisplaysEnabled({display}, true, kCGConfigureForSession);
    if (retry != kCGErrorSuccess)
      LOG_WARN("Could not restore macOS display {} after privacy: {}", display.id, static_cast<int>(retry));
  }
}

// Used when this process is about to exit and has no controller to schedule
// further recovery ticks. Give WindowServer time to apply accepted changes.
void FinishDisplayRestore(std::vector<MacPrivacyOutput>& displays) {
  const auto deadline = Clock::now() + std::chrono::seconds(2);
  for (;;) {
    RemoveRestoredDisplays(displays);
    if (displays.empty() || Clock::now() >= deadline) break;
    RestoreDisplays(displays);
    std::this_thread::sleep_for(kRestoreInterval);
  }
  if (!displays.empty())
    LOG_WARN("Could not confirm recovery of {} macOS privacy outputs", displays.size());
}

bool Isolated(CGDirectDisplayID target, bool replacing = false) {
  std::vector<CGDirectDisplayID> displays;
  if (!target || !OnlineDisplays(displays)) return false;
  if (!replacing && (CGDisplayIsActive(target) != 1 || CGDisplayIsInMirrorSet(target) != 0))
    return false;
  const auto session = CGSessionCopyCurrentDictionary();
  if (!session) return false;
  const bool on_console = CFDictionaryGetValue(session, kCGSessionOnConsoleKey) == kCFBooleanTrue;
  CFRelease(session);
  if (!on_console) return false;
  for (auto id : displays) {
    if (!replacing && id == target) continue;
    if (replacing && MacHeadlessDisplay::IsPrivacyDisplay(id) && !CGDisplayIsInMirrorSet(id)) continue;
    if (CGDisplayIsInMirrorSet(id) ||
        (CGDisplayIsActive(id) && !MacHeadlessDisplay::IsExtension(id))) return false;
  }
  // WindowServer can briefly make the existing extension main. Every
  // active output must still be one of our non-mirrored virtual displays.
  return !replacing || std::any_of(displays.begin(), displays.end(), [](auto id) {
    return CGDisplayIsActive(id) == 1 && MacHeadlessDisplay::IsPrivacyDisplay(id);
  });
}

bool GuardConnected(int socket, bool awaiting_reply = false) {
  pollfd channel{socket, POLLIN, 0};
  int result;
  do {
    result = poll(&channel, 1, 0);
  } while (result < 0 && errno == EINTR);
  return result == 0 || (awaiting_reply && result == 1 && channel.revents == POLLIN);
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

bool GuardReleased(int events, const timespec* timeout, bool* resize = nullptr) {
  struct kevent event{};
  int count;
  do {
    count = kevent(events, nullptr, 0, &event, 1, timeout);
  } while (count < 0 && errno == EINTR);
  if (resize) *resize = count == 1 && event.filter == EVFILT_READ &&
                        !(event.flags & (EV_EOF | EV_ERROR)) && event.data > 0;
  return count != 0;
}

// WindowServer publishes virtual targets and applies topology asynchronously.
template <class Predicate>
bool AwaitDisplay(int events, Clock::time_point deadline, Predicate ready) {
  const timespec no_wait{};
  while (!GuardReleased(events, &no_wait)) {
    if (ready()) return true;
    if (Clock::now() >= deadline) break;
    // CoreGraphics can keep the previous generation of display IDs until
    // the application has consumed WindowServer's reconfiguration events.
    @autoreleasepool {
      NSEvent* event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                         untilDate:[NSDate dateWithTimeIntervalSinceNow:0.025]
                                            inMode:NSDefaultRunLoopMode dequeue:YES];
      if (event) [NSApp sendEvent:event];
    }
  }
  return false;
}

// The same process retains the original panel snapshot across mode-table
// replacements. Only a verified virtual output can replace the live one.
void ServeViewports(int events, CGDirectDisplayID& target, CFTypeRef& owned,
                    Clock::time_point& release_after) {
  while (write(kGuardSocket, &target, sizeof(target)) == sizeof(target)) {
    bool resize = false;
    GuardReleased(events, nullptr, &resize);
    if (!resize) break;
    MacViewportConfig config{};
    if (recv(kGuardSocket, &config, sizeof(config), MSG_WAITALL) != sizeof(config)) break;
    if (config.source != target || !ValidMacViewport(config.requested, config.scale) ||
        !Isolated(target)) continue;
    // A previous descriptor cannot be retired during registration.
    if (!AwaitDisplay(events, release_after + std::chrono::milliseconds(50),
                      [&] { return Clock::now() >= release_after; })) break;
    CGDirectDisplayID next = 0;
    auto candidate = CreateMacPrivacyVirtualDisplay(next, config);
    if (!candidate) continue;
    const auto ready_at = Clock::now() + std::chrono::milliseconds(2500);
    const auto deadline = Clock::now() + std::chrono::seconds(4);
    const auto select = [&] {
      return SetMacViewportMode(next, config.requested, config.scale) ||
             (config.scale == 2 && SetMacViewportMode(next, config.requested, 1));
    };
    const bool ready = AwaitDisplay(events, deadline, [&] {
      return CGDisplayIsActive(next) == 1 && !CGDisplayIsInMirrorSet(next) && select();
    });
    if (ready && Isolated(target, true) &&
        SetDisplaysEnabled({{target, false, false, {}}}, false, kCGConfigureForAppOnly, next) == kCGErrorSuccess) {
      CFRelease(owned);
      owned = candidate;
      target = next;
      release_after = ready_at;
      // The new target is already verified. A failed mode selection after
      // promotion must not release the isolation lease.
      bool positioned = false;
      AwaitDisplay(events, deadline, [&] {
        if (!Isolated(target)) return false;
        if (CGDisplayIsMain(target) == 1) return select();
        if (!positioned) {
          positioned = true;
          SetDisplaysEnabled({}, false, kCGConfigureForAppOnly, target);
        }
        return false;
      });
    } else {
      std::this_thread::sleep_until(ready_at);
      CFRelease(candidate);
      AwaitDisplay(events, deadline, [&] { return Isolated(target); });
    }
  }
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
  // One descriptor per request. The owner waits for a target before
  // sending another descriptor, so EOF still cancels asynchronous setup.
  MacViewportConfig config{};
  static_assert(std::is_trivially_copyable_v<MacViewportConfig>);
  if (recv(kGuardSocket, &config, sizeof(config), MSG_WAITALL) != sizeof(config)) return 1;
  if (config.scale && (!ValidMacViewport(config.requested, config.scale) ||
                       CGDisplayIsMain(config.source) != 1)) return 1;
  const int events = WatchGuardOwner();
  if (events < 0) return 1;
  const timespec no_wait{};
  if (GuardReleased(events, &no_wait)) {
    close(events);
    return 0;
  }
  // Save origins before WindowServer inserts the new monitor. Do not
  // isolate a display that appeared during setup.
  std::vector<MacPrivacyOutput> original;
  if (config.scale && !GetEnabledDisplays(original)) {
    close(events);
    return 1;
  }
  [NSApplication sharedApplication];
  [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
  [NSApp finishLaunching];
  const auto deadline = Clock::now() + kSetupTimeout;
  CGDirectDisplayID target = 0;
  CFTypeRef owned_display = CreateMacPrivacyVirtualDisplay(target, config);
  if (!owned_display) {
    close(events);
    return 1;
  }
  auto release_after = Clock::now() + std::chrono::milliseconds(2500);
  std::vector<MacPrivacyOutput> displays;
  bool ready = AwaitDisplay(events, deadline, [&] {
    if (CGDisplayIsOnline(target) != 1) return false;
    if (!config.scale) return true;
    std::vector<CGDirectDisplayID> online;
    if (!OnlineDisplays(online) || CGDisplayIsActive(target) != 1) return false;
    const auto mode = CGDisplayCopyDisplayMode(target);
    if (!mode) return false;
    CGDisplayModeRelease(mode);
    return true;
  });
  // Establish a usable mode before taking any real display offline. Keep
  // the density actually selected, including a possible 1x fallback.
  int selected_scale = config.scale;
  if (ready && selected_scale && !SetMacViewportMode(target, config.requested, selected_scale)) {
    ready = selected_scale == 2 && SetMacViewportMode(target, config.requested, 1);
    selected_scale = 1;
  }
  // A new physical panel is never covered by headless consent. Reject
  // mirrors and recheck the selected source just before isolation.
  const auto eligible = [&] {
    if (!config.scale) return true;
    if (CGDisplayIsActive(config.source) != 1 || original.size() != displays.size()) return false;
    for (const auto& output : displays) {
      if (std::none_of(original.begin(), original.end(),
                       [&](const auto& old) { return old.id == output.id; }) ||
          CGDisplayIsInMirrorSet(output.id) != 0 ||
          (config.headless && (output.id != config.source ||
                               !MacHeadlessDisplay::NameFor(output.id)))) return false;
    }
    return true;
  };
  if (ready && GetEnabledDisplays(displays, target) && eligible() && !GuardReleased(events, &no_wait)) {
    if (config.scale) displays = original;
    // Promoting the virtual display to primary can reset it to the first
    // advertised mode. Reapply the negotiated mode on this same display
    // before the GUI requests its first frame. A matching mode is a no-op.
    const auto isolated = [&] {
      // On headless Macs CGMainDisplayID() can still name the disabled
      // source after WindowServer has made the target the main display.
      return Isolated(target) && (!selected_scale || CGDisplayIsMain(target) == 1);
    };
    if (SetDisplaysEnabled(displays, false, kCGConfigureForAppOnly, target) == kCGErrorSuccess &&
        AwaitDisplay(events, deadline, isolated) &&
        (!selected_scale || (SetMacViewportMode(target, config.requested, selected_scale) &&
                             isolated())) &&
        !GuardReleased(events, &no_wait))
      ServeViewports(events, target, owned_display, release_after);
    RestoreDisplays(displays);
  }
  // Match the headless manager's registration grace period. A fast resize
  // or a disappearing peer must not retire a just-created virtual display.
  if (config.scale) std::this_thread::sleep_until(release_after);
  CFRelease(owned_display);
  // The GUI may already have exited. Verify the physical outputs again after
  // retiring the virtual screen, while the guard can still repair the layout.
  FinishDisplayRestore(displays);
  close(events);
  return 0;
}

MacPrivacyDisplayOff::~MacPrivacyDisplayOff() {
  Stop();
  FinishDisplayRestore(previous_displays_);
}

bool MacPrivacyDisplayOff::Start(std::string& error, const MacViewportConfig& config) {
  if (!recovered()) {
    error = "Previous macOS privacy display cleanup is still pending";
    return false;
  }
  // The parent can repair the outputs even if the guard dies during setup.
  std::vector<MacPrivacyOutput> displays;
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
  const int no_sigpipe = 1;
  if (setsockopt(sockets[0], SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof(no_sigpipe)) ||
      send(sockets[0], &config, sizeof(config), 0) != sizeof(config) ||
      fcntl(sockets[0], F_SETFD, FD_CLOEXEC) < 0 ||
      fcntl(sockets[1], F_SETFD, FD_CLOEXEC) < 0) {
    close(sockets[0]);
    close(sockets[1]);
    error = "Cannot isolate the macOS display guard socket";
    return false;
  }
  posix_spawn_file_actions_t actions;
  posix_spawnattr_t attributes;
  pid_t child = -1;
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
      if (!result) result = posix_spawn(&child, executable, &actions, &attributes, args, *_NSGetEnviron());
      posix_spawnattr_destroy(&attributes);
    }
    posix_spawn_file_actions_destroy(&actions);
  }
  close(sockets[1]);
  if (result) {
    close(sockets[0]);
    error = "Cannot start macOS display guard";
    return false;
  }
  previous_displays_ = std::move(displays);
  child_ = child;
  socket_ = sockets[0];
  start_deadline_ = Clock::now() + kSetupTimeout;
  return true;
}

bool MacPrivacyDisplayOff::PollStart() {
  // Return to the input tap's run loop between reads, even for a partial ID.
  if (target_bytes_ < sizeof(guard_target_)) {
    auto* bytes = reinterpret_cast<char*>(&guard_target_);
    const auto count = recv(socket_, bytes + target_bytes_, sizeof(guard_target_) - target_bytes_,
                            MSG_DONTWAIT);
    if (count < 0) {
      const bool pending = errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
      return pending && Clock::now() < start_deadline_;
    }
    if (count == 0) return false;
    target_bytes_ += static_cast<size_t>(count);
    if (target_bytes_ < sizeof(guard_target_)) return Clock::now() < start_deadline_;
  }
  // The parent's topology can still be settling when the guard sends its ID.
  if (!guard_target_ || !GuardConnected(socket_)) return false;
  if (!Isolated(guard_target_)) return Clock::now() < start_deadline_;
  target_ = guard_target_;
  resizing_ = false;
  return true;
}

bool MacPrivacyDisplayOff::Resize(const MacViewportConfig& config) {
  if (resizing_ || config.source != target_ || !ValidMacViewport(config.requested, config.scale) ||
      !Healthy() || send(socket_, &config, sizeof(config), MSG_DONTWAIT) != sizeof(config)) return false;
  resizing_ = true;
  target_bytes_ = 0;
  start_deadline_ = Clock::now() + kSetupTimeout;
  return true;
}

bool MacPrivacyDisplayOff::Healthy() const {
  return running() && GuardConnected(socket_, resizing_) && Isolated(target_, resizing_);
}

bool MacPrivacyDisplayOff::HasOriginalDisplay(CGDirectDisplayID id) const {
  return std::any_of(previous_displays_.begin(), previous_displays_.end(),
                     [id](const auto& display) { return display.id == id; });
}

void MacPrivacyDisplayOff::Stop(bool wait) {
  if (socket_ >= 0) {
    shutdown(socket_, SHUT_RDWR);
    close(socket_);
    socket_ = -1;
    resizing_ = false;
    target_ = 0;
    target_bytes_ = 0;
    stop_deadline_ = Clock::now() + std::chrono::seconds(6);
  }
  if (child_ > 0) {
    while (true) {
      const auto result = waitpid(child_, nullptr, WNOHANG);
      if (result == child_ || (result < 0 && errno != EINTR)) break;
      if (Clock::now() >= stop_deadline_) {
        kill(child_, SIGKILL);
        while (waitpid(child_, nullptr, 0) < 0 && errno == EINTR) {}
        break;
      }
      if (!wait) return;
      usleep(10000);
    }
    child_ = -1;
    recovery_started_ = Clock::now();
    next_restore_ = recovery_started_;
  }
  const auto now = Clock::now();
  if (previous_displays_.empty() || now < next_restore_) return;
  const bool settled = now - recovery_started_ >= kTopologyGrace;
  RemoveRestoredDisplays(previous_displays_, settled);
  RestoreDisplays(previous_displays_);
  next_restore_ = Clock::now() + (settled ? kTopologyGrace : kRestoreInterval);
}

namespace {
struct SharedDisplay {
  std::mutex mutex;
  MacPrivacyDisplayOff guard;
  bool follow = false;
  bool privacy = false;
};
SharedDisplay& Shared() {
  static SharedDisplay display;
  return display;
}
}  // namespace

MacDisplayLease::~MacDisplayLease() { Stop(); }

bool MacDisplayLease::Supported() {
  if (__builtin_available(macOS 14.0, *)) {
    static const bool available = CanCreateMacVirtualDisplay() &&
                                  dlsym(RTLD_DEFAULT, "CGSConfigureDisplayEnabled");
    return available;
  }
  return false;
}

bool MacDisplayLease::Start(std::string& error, const MacViewportConfig* follow) {
  auto& shared = Shared();
  std::lock_guard lock(shared.mutex);
  if (acquired_ || (follow ? shared.follow : shared.privacy)) {
    error = "Another display transition is already active";
    return false;
  }
  if (follow && shared.privacy) {
    if (!shared.guard.Resize(*follow)) {
      error = "The isolated desktop is not available for window matching";
      return false;
    }
  } else if (!shared.follow) {
    if (!shared.guard.recovered()) shared.guard.Stop(false);
    if (!shared.guard.Start(error, follow ? *follow : MacViewportConfig{})) return false;
  }
  follow_ = follow != nullptr;
  (follow_ ? shared.follow : shared.privacy) = true;
  acquired_ = true;
  return true;
}

bool MacDisplayLease::PollStart() {
  auto& shared = Shared();
  std::lock_guard lock(shared.mutex);
  if (!acquired_ || !shared.guard.PollStart()) return false;
  target_ = shared.guard.target();
  return true;
}

bool MacDisplayLease::Resize(const MacViewportConfig& config) {
  auto& shared = Shared();
  std::lock_guard lock(shared.mutex);
  if (!acquired_ || !follow_ || !shared.guard.Resize(config)) return false;
  target_ = 0;
  return true;
}

bool MacDisplayLease::Healthy() const {
  auto& shared = Shared();
  std::lock_guard lock(shared.mutex);
  return acquired_ && target_ && (!follow_ || target_ == shared.guard.target()) && shared.guard.Healthy();
}

void MacDisplayLease::Stop(bool wait) {
  auto& shared = Shared();
  std::lock_guard lock(shared.mutex);
  if (acquired_) (follow_ ? shared.follow : shared.privacy) = false;
  acquired_ = false;
  target_ = 0;
  if (!shared.follow && !shared.privacy && !shared.guard.recovered()) shared.guard.Stop(wait);
}

bool MacDisplayLease::recovered() const {
  auto& shared = Shared();
  std::lock_guard lock(shared.mutex);
  return !acquired_ && (shared.follow || shared.privacy || shared.guard.recovered());
}

bool MacDisplayLease::PrivacyActive() {
  auto& shared = Shared();
  std::lock_guard lock(shared.mutex);
  return shared.privacy;
}

bool MacDisplayLease::PreservesDisplay(CGDirectDisplayID id) {
  auto& shared = Shared();
  // A removal can arrive while Start is registering the original outputs
  // or Stop is waiting for the guard. Let the next topology probe recheck.
  std::unique_lock lock(shared.mutex, std::try_to_lock);
  return !lock || shared.guard.HasOriginalDisplay(id);
}
}  // namespace crossdesk
