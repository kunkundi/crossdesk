#include "evdi_display.h"

#include <dlfcn.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>

#include "evdi_connector.h"
#include "evdi_frames.h"
#include "evdi_layout.h"
#include "rd_log.h"

extern char** environ;

namespace crossdesk {
namespace {
constexpr int kSocket = 3;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

struct GuardRequest {
  uint32_t id = 0, source = 0;
  DisplayResolution size{};
  char key[1025]{};
  bool extend = false;
};
struct Reply {
  uint32_t id, output;
  char failure[80]{};
  evdi::UiScale scale = evdi::UiScale::unavailable;
};

volatile sig_atomic_t stopping = 0;
void StopGuard(int) { stopping = 1; }

uint64_t Now() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
      Clock::now().time_since_epoch()).count();
}

// The optional libevdi 1.x ABI. No kernel headers, module insertion, device
// creation or elevated privileges are needed by the desktop executable.
class Driver final : public evdi::Connector {
 public:
  Driver() = default;
  Driver(const Driver&) = delete;
  Driver& operator=(const Driver&) = delete;
  ~Driver() override {
    Disconnect();
    if (handle_) close_(handle_);
    if (library_) dlclose(library_);
  }
  bool Load() {
    library_ = dlopen("libevdi.so.1", RTLD_NOW | RTLD_LOCAL);
    struct Version { int major, minor, patch; } version{};
    void (*get_version)(Version*) = nullptr;
    if (!library_ || !Symbol(get_version, "evdi_get_lib_version")) return false;
    get_version(&version);
    return version.major == 1 && version.minor >= 14 &&
        Symbol(check_, "evdi_check_device") && Symbol(open_, "evdi_open") &&
        Symbol(close_, "evdi_close") && Symbol(event_fd_, "evdi_get_event_ready") &&
        Symbol(api_.connect, "evdi_connect2") && Symbol(api_.disconnect, "evdi_disconnect") &&
        Symbol(api_.register_buffer, "evdi_register_buffer") &&
        Symbol(api_.unregister_buffer, "evdi_unregister_buffer") &&
        Symbol(api_.request_update, "evdi_request_update") &&
        Symbol(api_.grab_pixels, "evdi_grab_pixels") &&
        Symbol(api_.handle_events, "evdi_handle_events");
  }

  // libevdi 1.14 indexes a 64-entry device table. Do not pick an attached
  // DisplayLink monitor or try to take DRM master from Xorg.
  static bool Free(int card) {
    std::error_code ec;
    const auto name = "card" + std::to_string(card);
    // libevdi marks devices reserved for a USB parent with this symlink,
    // even when no physical monitor is currently plugged into the dock.
    const auto parent = "/sys/class/drm/" + name + "/device/device";
    if (access(parent.c_str(), F_OK) == 0 || errno != ENOENT) return false;
    const auto prefix = name + "-";
    std::filesystem::directory_iterator entries("/sys/class/drm", ec);
    for (; !ec && entries != std::filesystem::directory_iterator{}; entries.increment(ec)) {
      if (entries->path().filename().string().compare(0, prefix.size(), prefix) != 0) continue;
      std::string status;
      return (std::ifstream(entries->path() / "status") >> status) && status == "disconnected";
    }
    return false;
  }

  bool Find(bool claim) {
    if (access("/sys/devices/evdi", F_OK) || !Load()) return false;
    for (int card = 0; card < 64; ++card) {
      const auto path = "/dev/dri/card" + std::to_string(card);
      if (access(path.c_str(), R_OK | W_OK) || check_(card) != 0 || !Free(card)) continue;
      if (!claim) return true;
      handle_ = open_(card);
      if (!handle_) continue;
      const int fd = event_fd_(handle_);
      if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0 && Free(card)) {
        index = card;
        return true;
      }
      close_(handle_);
      handle_ = nullptr;
    }
    return false;
  }

  bool Claim() override { return Find(true); }
  bool Connect(const evdi::Edid& edid) override {
    return frames_.Start(api_, handle_, event_fd_(handle_), edid);
  }
  const char* CheckHealth() override { return frames_.Check(); }
  bool HasFrame(DisplayResolution size) const override { return frames_.HasFrame(size); }
  void Disconnect() override { frames_.Stop(); }

 private:
  template<class Fn>
  bool Symbol(Fn& fn, const char* name) {
    fn = reinterpret_cast<Fn>(dlsym(library_, name));
    return fn != nullptr;
  }
  void* library_ = nullptr;
  evdi::Device* handle_ = nullptr;
  int (*check_)(int) = nullptr;
  evdi::Device* (*open_)(int) = nullptr;
  void (*close_)(evdi::Device*) = nullptr;
  int (*event_fd_)(evdi::Device*) = nullptr;
  evdi::FrameApi api_{};
  evdi::FramePump frames_;
};

// A compositor can return to the EDID preferred mode after *any* resize,
// even after a target-sized DRM frame. Check the layout over a quiet period
// before allowing capture to resume. Never hold the X server grab while waiting.
const char* SettleMode(evdi::Layout& layout, evdi::Connector& driver,
                       evdi::Timing timing, bool first, evdi::UiScale* scale = nullptr) {
  const auto until = Clock::now() + (first ? 2500ms : 1800ms);
  const auto quiet = first ? 350ms : 250ms;
  auto stable_since = Clock::time_point{};
  bool checked_scale = false;
  int attempts = 0;
  pollfd parent{kSocket, 0, 0};
  const char* failure = "RandR did not settle at the requested size";
  while (!stopping && Clock::now() < until) {
    if (const auto* error = driver.CheckHealth()) return error;
    if (poll(&parent, 1, 0) > 0) return "controller disconnected";
    if (stable_since == Clock::time_point{} || !layout.Verify(timing.size)) {
      if (++attempts > 4) return "desktop manager repeatedly replaced virtual layout";
      if (!layout.Apply(timing)) {
        failure = layout.Failure();
        stable_since = {};
        if (poll(&parent, 1, 120) > 0) return "controller disconnected";
        continue;
      }
      stable_since = Clock::now();
      checked_scale = false;
    }
    // Give Mutter time to process RandR notifications. Its temporary
    // configuration can itself trigger a modeset, so recheck before ACK.
    if (!checked_scale && Clock::now() - stable_since >= 100ms && driver.HasFrame(timing.size)) {
      checked_scale = true;
      const auto result = layout.NormalizeScale(timing.size);
      if (scale) *scale = result;
      if (result == evdi::UiScale::applied) stable_since = Clock::now();
      continue;
    }
    if (Clock::now() - stable_since >= quiet) {
      if (driver.HasFrame(timing.size)) return nullptr;
      failure = "no completed EVDI frame at requested size";
    }
    if (poll(&parent, 1, 50) > 0) return "controller disconnected";
  }
  return failure;
}

int Spawn(int& child) {
  int pair[2];
  if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, pair)) return -1;
  posix_spawn_file_actions_t actions;
  int error = posix_spawn_file_actions_init(&actions);
  if (!error) {
    error = posix_spawn_file_actions_addclose(&actions, pair[0]);
    if (!error) error = posix_spawn_file_actions_adddup2(&actions, pair[1], kSocket);
    if (!error && pair[1] != kSocket) error = posix_spawn_file_actions_addclose(&actions, pair[1]);
    char exe[] = "/proc/self/exe";
    char* args[] = {exe, const_cast<char*>(kEvdiGuardArgument), nullptr};
    if (!error) error = posix_spawn(&child, exe, &actions, nullptr, args, environ);
    posix_spawn_file_actions_destroy(&actions);
  }
  close(pair[1]);
  if (!error) return pair[0];
  close(pair[0]);
  return -1;
}
}  // namespace

bool EvdiDisplay::Available(Display* display) {
  const char* enabled = std::getenv("CROSSDESK_EVDI");
  if ((enabled && std::strcmp(enabled, "0") == 0) || ScreenCount(display) != 1) return false;
  int major = 1, minor = 4;
  if (!XRRQueryVersion(display, &major, &minor) || (major == 1 && minor < 4)) return false;
  // An XRDP session can share /dev/dri with the console but has no PRIME providers.
  randr::XOwner<XRRProviderResources, XRRFreeProviderResources> providers(
      XRRGetProviderResources(display, DefaultRootWindow(display)), XRRFreeProviderResources);
  return providers && providers->nproviders >= 2 && Driver{}.Find(false);
}

EvdiDisplay::~EvdiDisplay() {
  Stop();
}

bool EvdiDisplay::Request(uint32_t source, const DisplayResolutionChange& change, bool extend) {
  if (!source || !change.request_id || !evdi::Timing{change.resolution}.Valid() ||
      change.display_key.empty() || change.display_key.size() > 1024) return false;
  if (!Active()) socket_ = Spawn(child_);
  if (!Active()) return false;
  GuardRequest command{change.request_id, source, change.resolution};
  command.extend = extend;
  std::memcpy(command.key, change.display_key.data(), change.display_key.size());
  request_ = command.id;
  heartbeat_ = Now();
  return send(socket_, &command, sizeof(command), MSG_NOSIGNAL) == sizeof(command);
}

EvdiDisplay::State EvdiDisplay::Poll() {
  if (!Active()) return State::failed;
  const auto now = Now();
  if (now - heartbeat_ >= 1000) {
    const GuardRequest ping{};
    if (send(socket_, &ping, sizeof(ping), MSG_NOSIGNAL) != sizeof(ping)) return State::failed;
    heartbeat_ = now;
  }
  Reply reply{};
  const auto n = recv(socket_, &reply, sizeof(reply), MSG_DONTWAIT);
  if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
    return request_ ? State::waiting : State::ready;
  if (n != sizeof(reply)) return State::failed;
  if (!reply.output || reply.id != request_) {
    reply.failure[sizeof(reply.failure) - 1] = 0;
    if (get_logger()) LOG_WARN("EVDI: request={} guard failure={}", reply.id, reply.failure);
    return State::failed;
  }
  request_ = 0;
  if (reply.failure[0]) {
    if (!output_ || reply.output != output_) return State::failed;
    reply.failure[sizeof(reply.failure) - 1] = 0;
    LOG_WARN("EVDI: request={} kept previous virtual mode, reason={}", reply.id, reply.failure);
    return State::unchanged;
  }
  output_ = reply.output;
  if (get_logger() && reply.scale == evdi::UiScale::applied)
    LOG_INFO("EVDI: request={} applied temporary GNOME UI scale=1", reply.id);
  if (get_logger() && reply.scale == evdi::UiScale::unconfirmed)
    LOG_WARN("EVDI: request={} temporary GNOME UI scale=1 not yet confirmed", reply.id);
  return State::ready;
}

bool EvdiDisplay::Stop() {
  if (!Active()) return true;
  close(socket_);
  socket_ = -1;
  request_ = output_ = 0;
  const auto deadline = Clock::now() + 3s;
  do {
    int status = 0;
    const auto ret = waitpid(child_, &status, WNOHANG);
    if (ret == child_) return WIFEXITED(status) && WEXITSTATUS(status) == 0;
    if (ret < 0 && errno != EINTR) return false;
    std::this_thread::sleep_for(10ms);
  } while (Clock::now() < deadline);
  // Never kill a guard in the middle of restoring a physical output.
  std::thread([child = child_] {
    while (waitpid(child, nullptr, 0) < 0 && errno == EINTR) {}
  }).detach();
  return false;
}

int RunEvdiGuard() {
  Driver driver;
  return evdi::Serve(driver);
}

int evdi::Serve(Connector& driver) {
  int type = 0;
  socklen_t length = sizeof(type);
  if (getsockopt(kSocket, SOL_SOCKET, SO_TYPE, &type, &length) || type != SOCK_SEQPACKET) return 1;
  for (auto sig : {SIGINT, SIGTERM, SIGHUP}) signal(sig, StopGuard);
  const auto failed = [](uint32_t request, const char* reason) {
    Reply reply{request, 0};
    std::strncpy(reply.failure, reason, sizeof(reply.failure) - 1);
    send(kSocket, &reply, sizeof(reply), MSG_NOSIGNAL);
  };
  evdi::Layout layout;
  bool saved = false;
  auto heartbeat = Clock::now();
  auto check = heartbeat;
  auto recover_until = heartbeat;
  auto check_scale = heartbeat;
  int retries = 0;
  DisplayResolution current{};
  while (!stopping && Clock::now() - heartbeat < 10s) {
    pollfd parent{kSocket, POLLIN, 0};
    if (poll(&parent, 1, 200) < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (parent.revents & (POLLERR | POLLHUP | POLLNVAL)) break;
    if (saved) {
      if (const auto* error = driver.CheckHealth()) {
        failed(0, error);
        break;
      }
    }
    if (saved && Clock::now() >= check) {
      // Cover delayed display policy while the host verifies X11 capture.
      // Do not keep fighting later user changes or an unrelated hotplug.
      if (!layout.Verify(current)) {
        if (Clock::now() >= recover_until || retries == 0) {
          failed(0, "virtual output disappeared or layout changed");
          break;
        }
        --retries;
        if (const auto* error = SettleMode(layout, driver, {current}, false)) {
          failed(0, error);
          break;
        }
      } else if (Clock::now() >= check_scale && Clock::now() < recover_until) {
        // GNOME may update XSettings later without changing the RandR layout.
        layout.NormalizeScale(current);
        check_scale = Clock::now() + 1500ms;
      }
      check = Clock::now() + (Clock::now() < recover_until ? 200ms : 1000ms);
    }
    if (!(parent.revents & POLLIN)) continue;
    GuardRequest cmd;
    if (recv(kSocket, &cmd, sizeof(cmd), 0) != sizeof(cmd)) break;
    heartbeat = Clock::now();
    if (!cmd.id) continue;
    const evdi::Timing timing{cmd.size};
    if (!timing.Valid() || cmd.key[1024]) break;
    if (!saved) {
      if (!driver.Claim() || stopping) {
        failed(cmd.id, "cannot claim a free EVDI device");
        break;
      }
      parent.events = 0;
      if (poll(&parent, 1, 0)) break;
      if (!layout.Save(cmd.source, cmd.key, cmd.extend)) {
        failed(cmd.id, "physical display changed or layout unsupported");
        break;
      }
      saved = true;
      const auto edid = evdi::MakeEdid(timing, 0x43530000u + driver.index);
      if (!driver.Connect(edid)) {
        failed(cmd.id, "cannot start EVDI frame worker");
        break;
      }
      // Xorg's modesetting driver must have attached the DRM device as a
      // sink. Never guess a provider by its (often ambiguous) name.
      const auto deadline = Clock::now() + 4s;
      while (!stopping && Clock::now() < deadline && !layout.Discover(edid)) {
        if (driver.CheckHealth() || poll(&parent, 1, 100) > 0) break;
      }
      if (const char* error = driver.CheckHealth()) {
        failed(cmd.id, error);
        break;
      }
      if (!layout.Output() || stopping || parent.revents) {
        failed(cmd.id, "no matching EDID on Xorg, check PRIME output provider");
        break;
      }
    }
    Reply reply{cmd.id, uint32_t(layout.Output())};
    const auto* error = SettleMode(layout, driver, timing, !current.width, &reply.scale);
    if (error) {
      // A rejected size must not switch a working privacy session back to
      // the panel. Revalidate the previous virtual mode before reusing it.
      if (!current.width || stopping || driver.CheckHealth() ||
          SettleMode(layout, driver, {current}, false)) {
        failed(cmd.id, error);
        break;
      }
      std::strncpy(reply.failure, error, sizeof(reply.failure) - 1);
    } else {
      current = cmd.size;
    }
    check = Clock::now() + 200ms;
    check_scale = Clock::now() + 600ms;
    recover_until = Clock::now() + 3s;
    retries = 2;
    if (send(kSocket, &reply, sizeof(reply), MSG_NOSIGNAL) != sizeof(reply)) break;
  }
  if (!saved) return 0;
  // Keep serving flips until the virtual CRTC is off. If Xorg stalls
  // during restoration the frame worker can still release the connector.
  driver.CheckHealth();
  layout.Restore();
  driver.Disconnect();
  // GNOME may re-enable the disconnected sink or scale the panel again.
  // Neither a successful pre-disconnect modeset nor a single snapshot
  // establishes that the original layout survived the hotplug.
  int stable = 0;
  const auto until = Clock::now() + 1800ms;
  while (Clock::now() < until) {
    std::this_thread::sleep_for(100ms);
    if (layout.Restored()) {
      if (++stable == 5) return 0;
    } else {
      stable = 0;
      layout.Restore();
    }
  }
  return layout.Restored() ? 0 : 1;
}

}  // namespace crossdesk
