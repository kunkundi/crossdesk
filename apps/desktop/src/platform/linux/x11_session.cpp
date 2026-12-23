#include "platform/linux/x11_session.h"

#include <display_stream_id.h>
#include <video_frame_rates.h>
#include <fcntl.h>
#include <nlohmann/json.hpp>
#include <openssl/sha.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <deque>
#include <optional>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <utility>

#include "platform/linux/input/keyboard/keyboard_capturer.h"
#include "platform/linux/input/mouse/mouse_controller.h"
#include "platform/linux/x11_greeter.h"
#include "rd_log.h"
#include "platform/linux/screen_capturer/screen_capturer_linux.h"
#include "platform/linux/screen_capturer/screen_capturer_x11.h"

namespace crossdesk {
namespace {
using namespace std::chrono_literals;

// Local protocol, both endpoints run the same installed executable. Only
// fixed-size display metadata travels from the greeter into the user account.
constexpr unsigned kProtocol = 5;
constexpr auto kHandshakeTimeout = 5s;
constexpr size_t kMaxDisplays = 16;
constexpr size_t kFrameBytes = 8192u * 8192u * 3 / 2;
using Binding = std::array<unsigned char, SHA256_DIGEST_LENGTH>;
Binding Digest(const std::string& binding) {
  Binding digest;
  SHA256(reinterpret_cast<const unsigned char*>(binding.data()), binding.size(), digest.data());
  return digest;
}
// Packet boundaries are preserved on SOCK_SEQPACKET. Only retry a syscall
// interrupted before any data was transferred.
template <typename Operation, typename... Args>
ssize_t TransferPacket(Operation transfer, Args... args) {
  ssize_t n;
  do {
    n = transfer(args...);
  } while (n < 0 && errno == EINTR);
  return n;
}

struct Geometry {
  unsigned count = 0;
  struct Display {
    int left, top, width, height, primary;
  };
  Display displays[kMaxDisplays]{};

  void Set(const std::vector<DisplayInfo>& outputs) {
    for (const auto& d : outputs) {
      if (count == kMaxDisplays) break;
      displays[count++] = {d.left, d.top, d.width, d.height, d.is_primary};
    }
  }

  bool Read(std::vector<DisplayInfo>& result, size_t limit, bool initial) const {
    if (!count || count > kMaxDisplays || (!initial && count < limit)) return false;
    std::vector<DisplayInfo> next;
    for (size_t i = 0; i < count && i < limit; ++i) {
      const auto& d = displays[i];
      // Slot zero must be usable at attach. Other connected outputs can
      // start disabled and keep their negotiated slot at 0x0 until enabled.
      const bool unavailable = (!initial || i != 0) && !d.width && !d.height;
      if ((!unavailable && (d.width <= 1 || d.height <= 1)) || d.width > 8192 || d.height > 8192 ||
          d.left < -131072 || d.top < -131072 || d.left > 131072 || d.top > 131072)
        return false;
      next.emplace_back(nullptr, MakeDisplayStreamId(i), d.primary != 0, d.left, d.top,
                        d.left + d.width, d.top + d.height);
    }
    result = std::move(next);
    return true;
  }
};
struct Layout {
  unsigned version = kProtocol;
  char session[64]{};
  Binding binding{};
  Geometry geometry;
  // XIDs are local to each X server. Match only complete, unique output
  // names across servers, without exposing connector names on the network.
  char connectors[kMaxDisplays][64]{};

  void SetDisplays(const std::vector<DisplayInfo>& displays) {
    geometry.Set(displays);
    for (size_t i = 0; i < geometry.count; ++i) {
      const auto& d = displays[i];
      if (d.handle && d.name.size() < sizeof(connectors[i]))
        std::memcpy(connectors[i], d.name.data(), d.name.size());
    }
  }

  std::string Connector(size_t index) const {
    if (index >= geometry.count || index >= kMaxDisplays ||
        connectors[index][sizeof(connectors[index]) - 1]) return {};
    return connectors[index];
  }

  int Find(const std::string& name, size_t limit) const {
    if (name.empty()) return -1;
    int found = -1;
    for (size_t i = 0; i < limit; ++i) {
      if (Connector(i) != name) continue;
      if (found >= 0) return -1;
      found = static_cast<int>(i);
    }
    return found;
  }
};
struct Report {
  enum Kind : unsigned { frame, layout, disconnect, disconnect_all, lock_policy, lock_result } kind;
  int slot = 0, width = 0, height = 0;
  unsigned revision = 0;
  Geometry geometry{};
  X11LockPolicy policy{};
  unsigned lock_token = 0;
  bool lock_accepted = false;

  void Send(int channel) const {
    const auto n = TransferPacket(send, channel, this, sizeof(*this), MSG_NOSIGNAL | MSG_DONTWAIT);
    if (n != sizeof(*this)) shutdown(channel, SHUT_RDWR);
  }
};
enum class Op : unsigned {
  start,
  stop,
  rate,
  wanted,
  select,
  ack,
  key,
  text,
  mouse,
  release,
  status,
  lock
};
struct Command {
  Op op;
  int value = 0;
  unsigned scan = 0;
  int down = 0, extended = 0;
  int button = 0, relative = 0, steps = 0, wheel = 0, display = -1;
  float x = 0, y = 0, dx = 0, dy = 0;
  X11LockRequest lock_request{};
};

struct Socket {
  int fd = -1;
  explicit Socket(int fd = -1) : fd(fd) {}
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;
  ~Socket() { Reset(); }
  void Reset(int next = -1) {
    if (fd >= 0) close(fd);
    fd = next;
  }
};

enum class InputStatus { Ready, Timeout, Closed };

InputStatus WaitInput(int fd, std::chrono::milliseconds timeout) {
  using namespace std::chrono;
  const auto deadline = steady_clock::now() + timeout;
  pollfd event{fd, POLLIN, 0};
  do {
    const int ready = poll(&event, 1, timeout.count());
    if (ready > 0) return event.revents == POLLIN ? InputStatus::Ready : InputStatus::Closed;
    if (ready == 0) break;
    if (errno != EINTR) return InputStatus::Closed;
    timeout = ceil<milliseconds>(deadline - steady_clock::now());
  } while (timeout > 0ms);
  return InputStatus::Timeout;
}

// A fresh sealed, sparse buffer per agent. Never map a descriptor provided
// by the display manager. The producer cannot reuse a frame until its ACK.
struct Buffer {
  unsigned char* data = nullptr;
  ~Buffer() { Reset(); }
  void Reset() {
    if (data) munmap(data, kFrameBytes);
    data = nullptr;
  }
  bool Map(int fd, int prot) {
    Reset();
    auto* ptr = mmap(nullptr, kFrameBytes, prot, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) return false;
    data = static_cast<unsigned char*>(ptr);
    return true;
  }
  bool Share(int channel) {
    Socket file{memfd_create("crossdesk-x11", MFD_CLOEXEC | MFD_ALLOW_SEALING)};
    if (file.fd < 0 || ftruncate(file.fd, kFrameBytes) ||
        fcntl(file.fd, F_ADD_SEALS, F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL) ||
        !Map(file.fd, PROT_READ))
      return false;
    return Transfer(channel, file, true);
  }
  bool Receive(int channel) {
    Socket file;
    return WaitInput(channel, kHandshakeTimeout) == InputStatus::Ready &&
           Transfer(channel, file, false) && Map(file.fd, PROT_WRITE);
  }
  static bool Transfer(int channel, Socket& file, bool send_fd) {
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
    unsigned version = kProtocol;
    iovec io{&version, sizeof(version)};
    msghdr msg{};
    msg.msg_iov = &io;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof(control);
    auto* c = CMSG_FIRSTHDR(&msg);
    if (send_fd) {
      c->cmsg_level = SOL_SOCKET;
      c->cmsg_type = SCM_RIGHTS;
      c->cmsg_len = CMSG_LEN(sizeof(int));
      std::memcpy(CMSG_DATA(c), &file.fd, sizeof(file.fd));
      return TransferPacket(sendmsg, channel, &msg, MSG_NOSIGNAL) == sizeof(version);
    }
    const auto n = TransferPacket(recvmsg, channel, &msg, MSG_CMSG_CLOEXEC);
    c = CMSG_FIRSTHDR(&msg);
    if (n <= 0 || !c || c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS ||
        c->cmsg_len != CMSG_LEN(sizeof(int)))
      return false;
    std::memcpy(&file.fd, CMSG_DATA(c), sizeof(file.fd));
    return n == sizeof(version) && !(msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) &&
           version == kProtocol;
  }
};

bool DesktopSocket(Socket& socket, bool listen_for_gui) {
  sockaddr_un addr{AF_UNIX};
  const auto name = "crossdesk-x11-host-" + std::to_string(getuid());
  std::memcpy(addr.sun_path + 1, name.data(), name.size());
  const auto length = offsetof(sockaddr_un, sun_path) + 1 + name.size();
  auto* address = reinterpret_cast<sockaddr*>(&addr);
  socket.Reset(::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
  if (socket.fd < 0) return false;
  if (listen_for_gui) return bind(socket.fd, address, length) == 0 && listen(socket.fd, 2) == 0;
  return connect(socket.fd, address, length) == 0 &&
         X11Greeter::AuthorizedPeer(socket.fd, X11Greeter::Peer::Profile);
}

struct DesktopStatus {
  Binding binding;
  std::atomic<bool> online{false}, changed{false};
  std::mutex mutex;
  unsigned revision = 0;
  std::vector<std::string> ids;
  std::optional<X11LockRequest> lock_request;
};

// Runs in the actual X11 session. The service never gets DISPLAY, Xauthority
// or an open X connection. Destroying an X server can only kill its own agent.
class Agent {
  using Clock = std::chrono::steady_clock;

 public:
  Agent(int channel, const X11Greeter& session, DesktopStatus* desktop = nullptr)
      : channel_(channel), session_(session), desktop_(desktop) {}
  ~Agent() {
    capture_.Stop();
    for (const auto& [key, scan, extended] : pressed_)
      keyboard_.SendKeyboardCommand(key, false, scan, extended);
    mouse_.ReleasePressedButtons();
  }
  bool Run(Clock::time_point deadline = Clock::now() + kHandshakeTimeout) {
    const auto frame = [this](unsigned char* data, int size, int w, int h, const char* stream,
                              const MiniRtcNativeVideoFrame*) {
      if (!data || w <= 0 || h <= 0 || w > 8192 || h > 8192 || ((w | h) & 1) ||
          size != w * h * 3 / 2 || !session_.Active() || pending_.exchange(true))
        return;
      const int slot = slot_.load();
      if (!stream || MakeDisplayStreamId(slot) != stream) {
        pending_ = false;
        return;
      }
      std::memcpy(buffer_.data, data, size);
      SendReport({Report::frame, slot, w, h});
    };
    // Both the greeter and the desktop can be active before RandR is ready.
    // Retry on the original socket within the host's handshake deadline.
    std::vector<DisplayInfo> displays;
    for (auto delay = 100ms; ; delay = std::min(1000ms, delay * 2)) {
      if (Clock::now() >= deadline || !session_.Active()) return false;
      if (capture_.Init(60, frame) == 0) {
        displays = capture_.GetDisplayInfoList();
        if (displays.size() > kMaxDisplays) return false;
        if (!displays.empty() && mouse_.Init(displays) == 0) break;
      }
      const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
      if (left <= 0ms || WaitInput(channel_, std::min(delay, left)) != InputStatus::Timeout)
        return false;
    }
    if (Clock::now() >= deadline || !session_.Active()) return false;
    Layout layout;
    if (desktop_) layout.binding = desktop_->binding;
    if (session_.Session().size() >= sizeof(layout.session)) return false;
    std::strcpy(layout.session, session_.Session().c_str());
    layout.SetDisplays(displays);
    const auto sent = TransferPacket(send, channel_, &layout, sizeof(layout), MSG_NOSIGNAL);
    if (sent != sizeof(layout) || !buffer_.Receive(channel_)) return false;
    frame_generation_ = mouse_generation_ = ScreenCapturerX11::DisplayGeneration();
    auto check_layout = Clock::now() + 100ms;
    while (session_.Active()) {
      const auto status = WaitInput(channel_, 100ms);
      if (status == InputStatus::Closed || !session_.Active()) break;
      if (status == InputStatus::Ready && !Dispatch()) break;
      // An unplugged output stops producing frames. Continuous pointer input
      // must not keep the layout report waiting for an idle socket.
      const auto now = Clock::now();
      if (now >= check_layout) {
        check_layout = now + 100ms;
        if (!pending_.exchange(true)) SendReport({Report::layout});
      }
    }
    return true;
  }

 private:
  void SendReport(Report report) {
    const auto generation = ScreenCapturerX11::DisplayGeneration();
    if (frame_generation_ != generation) {
      report.geometry.Set(capture_.GetDisplayInfoList());
      frame_generation_ = generation;
    } else if (report.kind == Report::layout) {
      pending_ = false;
      return;
    }
    report.Send(channel_);
  }

  bool Dispatch() {
    Command cmd{};
    char text[kMaxTextInputBytes];
    iovec io[]{{&cmd, sizeof(cmd)}, {text, sizeof(text)}};
    msghdr msg{};
    msg.msg_iov = io;
    msg.msg_iovlen = 2;
    const auto n = TransferPacket(recvmsg, channel_, &msg, 0);
    if (n < static_cast<ssize_t>(sizeof(cmd)) || msg.msg_flags & MSG_TRUNC) return false;
    switch (cmd.op) {
      case Op::status: {
        if (!desktop_) return false;
        auto ids = nlohmann::json::parse(text, text + (n - sizeof(cmd)));
        std::lock_guard lock(desktop_->mutex);
        desktop_->ids = ids.get<std::vector<std::string>>();
        desktop_->revision = cmd.scan;
        desktop_->online = cmd.value != 0;
        desktop_->changed = true;
        break;
      }
      case Op::lock: {
        if (!desktop_) return false;
        std::lock_guard lock(desktop_->mutex);
        desktop_->lock_request = cmd.lock_request;
        desktop_->changed = true;
        break;
      }
      case Op::start:
        capture_.SetCaptureFrameRate(std::clamp(cmd.value, 1, kVideoFrameRates.back()));
        return capture_.Start(true) == 0;
      case Op::stop:
        capture_.Stop();
        break;
      case Op::rate:
        capture_.SetCaptureFrameRate(std::clamp(cmd.value, 1, kVideoFrameRates.back()));
        break;
      case Op::wanted:
        capture_.SetVideoWanted(cmd.value != 0);
        break;
      case Op::select:
        if (capture_.SwitchTo(cmd.value)) return false;
        slot_ = cmd.value;
        break;
      case Op::ack:
        pending_ = false;
        break;
      case Op::release:
        mouse_.ReleasePressedButtons(cmd.value);
        break;
      case Op::mouse: {
        if (cmd.button < MouseFlag::move || cmd.button > MouseFlag::forward_up) return false;
        // Monitor positions can change without a resize, even when video
        // is paused. Refresh on the input thread before mapping the click.
        const auto generation = ScreenCapturerX11::DisplayGeneration();
        if (mouse_generation_ != generation) {
          mouse_.UpdateDisplayInfoList(capture_.GetDisplayInfoList());
          mouse_generation_ = generation;
        }
        RemoteAction action{};
        action.type = ControlType::mouse;
        action.mouse_display = cmd.display;
        action.m = {
            cmd.x,  cmd.y,  cmd.steps, static_cast<MouseFlag>(cmd.button), cmd.relative != 0,
            cmd.dx, cmd.dy, cmd.wheel};
        mouse_.SendMouseCommand(action, cmd.value);
        break;
      }
      case Op::key: {
        const auto key = std::make_tuple(cmd.value, cmd.scan, cmd.extended != 0);
        if (keyboard_.SendKeyboardCommand(cmd.value, cmd.down, cmd.scan, cmd.extended) == 0) {
          if (cmd.down)
            pressed_.insert(key);
          else
            pressed_.erase(key);
        }
        break;
      }
      case Op::text: {
        TextInputContext context;
        context.can_continue = [this] { return session_.Active(); };
        keyboard_.SendTextCommand(std::string(text, n - sizeof(cmd)), context);
        break;
      }
      default:
        return false;
    }
    return true;
  }

  int channel_;
  const X11Greeter& session_;
  DesktopStatus* desktop_;
  Buffer buffer_;
  std::atomic<bool> pending_{false};
  std::atomic<int> slot_{0};
  uint64_t frame_generation_ = 0, mouse_generation_ = 0;
  std::set<std::tuple<int, unsigned, bool>> pressed_;
  PlatformKeyboardCapturer keyboard_;
  PlatformMouseController mouse_;
  ScreenCapturerX11 capture_{kMaxDisplays};
};

}  // namespace

struct X11SessionHost::State {
  explicit State(X11Greeter& session) : session(session) {}
  X11Greeter& session;
  Socket listener, candidate, channel;
  Buffer buffer;
  std::mutex mutex;
  std::vector<DisplayInfo> displays;
  Layout login_layout;
  unsigned capture_epoch = 0;
  ScreenCapturer::cb_desktop_data deliver;
  int slot = 0;
  int rate = 60;
  bool started = false;
  bool wanted = true;
  bool presented = false;
  bool agent_has_frame = false;
  Binding binding{};
  std::vector<std::string> controllers;
  unsigned revision = 0;
  bool online = false;
  bool host_info_changed = false;
  std::optional<X11LockPolicy> lock_policy;
  unsigned lock_token = 0;
  std::optional<bool> lock_result;

  struct Pending {
    Command command;
    std::string text;
    std::chrono::steady_clock::time_point queued;
  };
  std::deque<Pending> outbox;

  // Called with mutex held. SOCK_SEQPACKET either accepts the entire
  // message or leaves it unsent. Never block the RTC or input thread.
  enum class WriteResult { Sent, Blocked, Closed };
  WriteResult TrySend(Command command, const std::string& text) {
    iovec io[]{{&command, sizeof(command)}, {const_cast<char*>(text.data()), text.size()}};
    msghdr msg{};
    msg.msg_iov = io;
    msg.msg_iovlen = text.empty() ? 1 : 2;
    const auto n = TransferPacket(sendmsg, channel.fd, &msg, MSG_NOSIGNAL | MSG_DONTWAIT);
    if (n == static_cast<ssize_t>(sizeof(command) + text.size())) return WriteResult::Sent;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return WriteResult::Blocked;
    return WriteResult::Closed;
  }

  bool FailChannel() {
    // The agent releases held keys/buttons on EOF. Never discard a key
    // edge and continue executing later commands out of sequence.
    outbox.clear();
    shutdown(channel.fd, SHUT_RDWR);
    return false;
  }

  bool Send(Command command, const std::string& text = {}) {
    if (channel.fd < 0) return false;
    if (outbox.empty()) {
      const auto result = TrySend(command, text);
      if (result == WriteResult::Sent) return true;
      if (result == WriteResult::Closed) return FailChannel();
    } else if (command.op == Op::mouse && command.button == MouseFlag::move && !command.relative) {
      auto& last = outbox.back().command;
      if (last.op == Op::mouse && last.button == MouseFlag::move && !last.relative &&
          last.value == command.value && last.display == command.display) {
        last = command;
        return true;
      }
    }
    if (outbox.size() >= 256) return FailChannel();
    outbox.push_back({command, text, std::chrono::steady_clock::now()});
    return true;
  }

  bool Flush() {
    while (!outbox.empty()) {
      const auto& item = outbox.front();
      if (std::chrono::steady_clock::now() - item.queued >= std::chrono::seconds(2))
        return FailChannel();
      const auto result = TrySend(item.command, item.text);
      if (result == WriteResult::Blocked) return true;
      if (result == WriteResult::Closed) return FailChannel();
      outbox.pop_front();
    }
    return true;
  }

  int Input(Command command, const std::string& text = {}) {
    std::lock_guard lock(mutex);
    // A detached agent releases its own keys. A monitor switch, however,
    // keeps the same X keyboard and must deliver releases before the next frame.
    const bool key_up = command.op == Op::key && !command.down;
    if (!agent_has_frame || !session.Active()) return key_up ? 0 : -1;
    if (!presented && !key_up) return -1;
    if (command.op == Op::mouse && command.value != slot) return -1;
    return Send(command, text) ? 0 : -1;
  }

  static bool Available(const DisplayInfo& d) { return d.width > 1 && d.height > 1; }

  // Caller holds mutex. Only commit the new routing after the agent has
  // accepted the command (or it is queued for in-order delivery).
  bool Select(int target) {
    if (target < 0 || static_cast<size_t>(target) >= displays.size() || !Available(displays[target]))
      return false;
    if (target == slot) return true;
    if (!Send({Op::select, target})) return false;
    slot = target;
    presented = false;
    return true;
  }

  bool Attach(int fd, bool desktop) {
    Layout layout{};
    const auto n = TransferPacket(recv, fd, &layout, sizeof(layout), MSG_DONTWAIT | MSG_TRUNC);
    if (n != sizeof(layout) || layout.version != kProtocol || !layout.session[0] ||
        layout.session[sizeof(layout.session) - 1] || (desktop && layout.binding != binding) ||
        !session.BindAgent(fd, desktop, layout.session))
      return false;
    std::lock_guard lock(mutex);
    // The greeter layout includes slots for connected but disabled outputs.
    const auto limit = desktop ? login_layout.geometry.count : kMaxDisplays;
    if (!layout.geometry.Read(displays, limit, true) || !buffer.Share(fd)) return false;
    channel.Reset(fcntl(fd, F_DUPFD_CLOEXEC, 3));
    if (channel.fd < 0) return false;
    if (!desktop) {
      login_layout = layout;
    } else {
      const auto previous = login_layout.Connector(slot);
      const int match = login_layout.Find(previous, login_layout.geometry.count) == slot
                            ? layout.Find(previous, displays.size()) : -1;
      if (!previous.empty()) slot = match >= 0 && Available(displays[match]) ? match : 0;
      else if (slot >= static_cast<int>(displays.size()) || !Available(displays[slot])) slot = 0;
    }
    capture_epoch = desktop ? 2 : 1;
    host_info_changed = desktop;
    agent_has_frame = presented = false;
    return Send({Op::select, slot}) && (!started || Start());
  }

  bool Start() {
    return channel.fd < 0 || (Send({Op::start, rate}) && (wanted || Send({Op::wanted, false})));
  }

  struct Capture final : ScreenCapturerLinux {
    State& host;
    explicit Capture(State& state) : host(state) {}
    int Init(int fps, cb_desktop_data cb) override {
      host.rate = fps;
      host.deliver = std::move(cb);
      return 0;
    }
    int Start(bool) override {
      std::lock_guard lock(host.mutex);
      host.started = true;
      return host.Start() ? 0 : -1;
    }
    int Stop() override {
      std::lock_guard lock(host.mutex);
      host.started = host.presented = false;
      host.Send({Op::stop});
      return 0;
    }
    int Destroy() override {
      host.deliver = {};
      return 0;
    }
    std::vector<DisplayInfo> GetDisplayInfoList() override {
      std::lock_guard lock(host.mutex);
      return host.displays;
    }
    void SetCaptureFrameRate(int fps) override {
      std::lock_guard lock(host.mutex);
      if (host.rate == fps) return;
      host.rate = fps;
      if (host.started) host.Send({Op::rate, fps});
    }
    void SetVideoWanted(bool wanted) override {
      std::lock_guard lock(host.mutex);
      if (host.wanted == wanted) return;
      host.wanted = wanted;
      if (host.started) host.Send({Op::wanted, wanted});
    }
    int GetCurrentMonitorIndex() const override {
      std::lock_guard lock(host.mutex);
      return host.slot;
    }
    int SwitchTo(int slot) override {
      std::lock_guard lock(host.mutex);
      return host.Select(slot) ? 0 : -1;
    }
    int ResetToInitialMonitor() override { return SwitchTo(0); }
    int Pause(int) override { return Stop(); }
    int Resume(int slot) override { return SwitchTo(slot) ? -1 : Start(true); }
    bool RefreshIdleDisplays(const std::function<bool(size_t)>&) override { return false; }
    const char* CaptureMethod() const override { return "X11"; }
  };

  struct Keyboard final : KeyboardCapturer {
    State& host;
    explicit Keyboard(State& state) : host(state) {}
    int Hook(OnKeyAction, void*) override { return -1; }
    int Unhook() override { return 0; }
    bool SupportsTextInput() const override { return true; }
    int SendTextCommand(const std::string& text, const TextInputContext& ctx) override {
      if (text.size() > kMaxTextInputBytes || (ctx.can_continue && !ctx.can_continue())) return -1;
      return host.Input({Op::text}, text);
    }
    int SendKeyboardCommand(int key, bool down, uint32_t scan, bool extended) override {
      return host.Input({Op::key, key, scan, down, extended});
    }
  };

  struct Mouse final : MouseController {
    State& host;
    explicit Mouse(State& state) : host(state) {}
    int Init(std::vector<DisplayInfo>) override { return 0; }
    int Destroy() override { return 0; }
    unsigned ReleasePressedButtons(unsigned mask) override {
      std::lock_guard lock(host.mutex);
      if (!host.agent_has_frame || !host.session.Active()) return mask;
      return host.Send({Op::release, static_cast<int>(mask)}) ? mask : 0;
    }
    int SendMouseCommand(RemoteAction action, int slot, uint64_t) override {
      const auto& m = action.m;
      return host.Input({Op::mouse, slot, 0, 0, 0, m.flag, m.relative, m.s, m.wheel_delta,
                         action.mouse_display, m.x, m.y, m.dx, m.dy});
    }
  };
};

X11SessionHost::X11SessionHost(X11Greeter& session) : state_(std::make_unique<State>(session)) {}
X11SessionHost::~X11SessionHost() { Detach(); }
size_t X11SessionHost::StreamCount() const { return state_->login_layout.geometry.count; }
ScreenCapturer* X11SessionHost::Capture() { return new State::Capture(*state_); }
KeyboardCapturer* X11SessionHost::Keyboard() { return new State::Keyboard(*state_); }
MouseController* X11SessionHost::Mouse() { return new State::Mouse(*state_); }

bool X11SessionHost::Open(const std::string& binding) {
  state_->binding = Digest(binding);
  return DesktopSocket(state_->listener, true) &&
         WaitInput(STDIN_FILENO, kHandshakeTimeout) == InputStatus::Ready &&
         state_->Attach(STDIN_FILENO, false);
}

void X11SessionHost::Detach() {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  s.session.Revoke();
  s.capture_epoch = 0;
  s.agent_has_frame = s.presented = false;
  s.outbox.clear();
  s.lock_policy.reset();
  s.lock_result.reset();
  if (s.channel.fd >= 0) shutdown(s.channel.fd, SHUT_RDWR);
  s.channel.Reset();
  s.buffer.Reset();
}

X11SessionHost::DesktopResult X11SessionHost::AcceptDesktop() {
  auto& s = *state_;
  if (s.candidate.fd < 0) {
    s.candidate.Reset(accept4(s.listener.fd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK));
    if (s.candidate.fd < 0) return DesktopResult::Waiting;
    if (!X11Greeter::AuthorizedPeer(s.candidate.fd, X11Greeter::Peer::Desktop)) {
      s.candidate.Reset();
      return DesktopResult::Waiting;
    }
  }
  // Keep servicing RTC and the handoff deadline while the GUI opens X11.
  const auto status = WaitInput(s.candidate.fd, 0ms);
  if (status == InputStatus::Timeout) return DesktopResult::Waiting;
  const bool attached = status == InputStatus::Ready && s.Attach(s.candidate.fd, true);
  s.candidate.Reset();
  s.listener.Reset();
  return attached ? DesktopResult::Attached : DesktopResult::Rejected;
}

// Only the service event loop changes the active endpoint or unmaps its
// buffer. No socket lock is held while delivering data to MiniRTC.
bool X11SessionHost::Pump(std::vector<std::string>& disconnect) {
  auto& s = *state_;
  if (!s.session.Active()) return false;
  // Wake immediately for a frame or a disconnect. Keep the regular GUI
  // maintenance cadence while video is idle.
  pollfd event{s.channel.fd, POLLIN, 0};
  {
    std::lock_guard lock(s.mutex);
    if (!s.Flush()) return false;
    if (!s.outbox.empty()) event.events |= POLLOUT;
  }
  const int ready = poll(&event, 1, 16);
  if (!ready || (ready < 0 && errno == EINTR)) return true;
  if (ready < 0 || (event.revents & (POLLERR | POLLHUP | POLLNVAL)) || !s.session.Active())
    return false;
  if (event.revents & POLLOUT) {
    std::lock_guard lock(s.mutex);
    if (!s.Flush()) return false;
  }
  if (!(event.revents & POLLIN)) return true;
  Report f{};
  const auto n = TransferPacket(recv, s.channel.fd, &f, sizeof(f), MSG_DONTWAIT | MSG_TRUNC);
  if (n < 0 && errno == EAGAIN) return true;
  if (n != sizeof(f)) return false;
  if (f.kind == Report::lock_policy || f.kind == Report::lock_result) {
    if (!s.revision) return false;
    if (f.kind == Report::lock_policy) {
      std::lock_guard lock(s.mutex);
      if (s.lock_policy != f.policy) s.host_info_changed = true;
      s.lock_policy = f.policy;
    } else if (f.lock_token && f.lock_token == s.lock_token) {
      s.lock_result = f.lock_accepted;
    }
    return true;
  }
  if (f.kind == Report::disconnect || f.kind == Report::disconnect_all) {
    // Only an attached desktop receives the controller list. Ignore a
    // selection from an old list instead of disconnecting a different peer.
    if (!s.revision) return false;
    if (f.kind == Report::disconnect_all)
      disconnect = s.controllers;
    else if (f.revision == s.revision && f.slot >= 0 &&
             static_cast<size_t>(f.slot) < s.controllers.size())
      disconnect.push_back(s.controllers[f.slot]);
    return true;
  }
  if (f.kind == Report::layout) {
    if (!f.geometry.count) return false;
  } else if (f.kind != Report::frame || f.width <= 0 || f.height <= 0 ||
             (f.width | f.height) & 1 || f.width > 8192 || f.height > 8192) {
    return false;
  }
  bool reset = false;
  {
    std::lock_guard lock(s.mutex);
    if (f.geometry.count) {
      std::vector<DisplayInfo> next;
      if (!f.geometry.Read(next, s.displays.size(), false)) return false;
      // A layout can arrive without a frame while video is paused. Gate
      // input and reset the encoder on the first frame of the new geometry.
      if (next != s.displays) {
        if (next[s.slot] != s.displays[s.slot]) s.presented = false;
        s.host_info_changed = true;
        s.displays = std::move(next);
      }
      // XRandR keeps disconnected outputs in their negotiated slots. Do not
      // let a stale frame revive one, or route input to a screen not yet seen.
      if (!State::Available(s.displays[s.slot])) {
        const auto first = std::find_if(s.displays.begin(), s.displays.end(), State::Available);
        if (first != s.displays.end() && !s.Select(static_cast<int>(first - s.displays.begin())))
          return false;
        return s.Send({Op::ack});
      }
    }
    if (f.kind == Report::layout || !s.started || f.slot != s.slot ||
        !State::Available(s.displays[s.slot])) return s.Send({Op::ack});
    auto& d = s.displays[f.slot];
    const bool resized = d.width != f.width || d.height != f.height;
    if (resized) s.host_info_changed = true;
    reset = !s.presented || resized;
    d.right = d.left + (d.width = f.width);
    d.bottom = d.top + (d.height = f.height);
  }
  if (reset) s.deliver(nullptr, ScreenCapturer::kBackendReset, 0, 0, nullptr, nullptr);
  s.deliver(s.buffer.data, f.width * f.height * 3 / 2, f.width, f.height,
            MakeDisplayStreamId(f.slot).c_str(), nullptr);
  std::lock_guard lock(s.mutex);
  if (s.slot == f.slot && s.started) s.agent_has_frame = s.presented = true;
  return s.Send({Op::ack});
}

bool X11SessionHost::Publish(bool online, const std::vector<std::string>& controllers) {
  auto& s = *state_;
  if (s.revision && controllers == s.controllers && online == s.online) return true;
  const auto ids = nlohmann::json(controllers).dump();
  if (ids.size() > kMaxTextInputBytes) return false;
  s.online = online;
  if (controllers != s.controllers) s.host_info_changed = true;
  s.controllers = controllers;
  std::lock_guard lock(s.mutex);
  return s.Send({Op::status, online, ++s.revision}, ids);
}

bool X11SessionHost::TakeHostInfoChange() {
  return std::exchange(state_->host_info_changed, false);
}

X11SessionHost::CaptureStatus X11SessionHost::CurrentCapture() const {
  std::lock_guard lock(state_->mutex);
  return {state_->capture_epoch, state_->slot};
}

std::optional<X11LockPolicy> X11SessionHost::LockPolicy() const {
  std::lock_guard lock(state_->mutex);
  return state_->lock_policy;
}

bool X11SessionHost::RequestLock(const std::string& id,
                                 std::chrono::steady_clock::time_point deadline) {
  auto& s = *state_;
  if (!s.lock_policy || s.lock_policy->automatic || s.lock_policy->other_controllers ||
      s.controllers.size() != 1 || s.controllers.front() != id ||
      std::chrono::steady_clock::now() >= deadline)
    return false;
  if (!++s.lock_token) ++s.lock_token;
  s.lock_result.reset();
  Command cmd{Op::lock};
  cmd.lock_request = {s.lock_token, s.revision, deadline};
  std::lock_guard lock(s.mutex);
  return s.Send(cmd);
}

std::optional<bool> X11SessionHost::TakeLockResult() {
  return std::exchange(state_->lock_result, std::nullopt);
}

static bool ConnectGreeter(const X11Greeter& greeter) {
  Socket socket{::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0)};
  sockaddr_un addr{AF_UNIX, "/run/crossdesk-x11-profile.sock"};
  if (socket.fd < 0 || connect(socket.fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) ||
      !X11Greeter::AuthorizedPeer(socket.fd, X11Greeter::Peer::ServiceManager))
    return false;
  return Agent(socket.fd, greeter).Run();
}

int RunX11GreeterAgent(const X11Greeter& greeter) {
  // The user profile can still be unavailable early in boot. Back off
  // without repeatedly restarting the system unit or blocking an update.
  for (int delay = 2; greeter.Active(); delay = std::min(60, 2 * delay)) {
    if (ConnectGreeter(greeter)) return 0;
    for (int i = 0; i < delay && greeter.Active(); ++i)
      std::this_thread::sleep_for(std::chrono::seconds(1));
  }
  return 0;
}

struct X11DesktopAgent::State : DesktopStatus {
  Socket socket;
  X11Greeter session;
  std::optional<X11LockPolicy> sent_policy;
  std::atomic<bool> running{true};
  bool active_on_exit = false;
  std::thread thread;
};

X11DesktopAgent::X11DesktopAgent(int socket, std::string binding)
    : state_(std::make_unique<State>()) {
  state_->socket.Reset(socket);
  state_->binding = Digest(binding);
  state_->thread = std::thread([this] {
    try {
      auto& session = state_->session;
      const auto deadline = std::chrono::steady_clock::now() + X11SessionHost::kDesktopTimeout;
      if (session.WaitForDesktop(state_->socket.fd, deadline)) {
        Agent(state_->socket.fd, session, state_.get()).Run(deadline);
        state_->active_on_exit = session.Active();
      }
    } catch (const std::exception&) {
      LOG_WARN("X11 desktop agent stopped");
    }
    shutdown(state_->socket.fd, SHUT_RDWR);
    state_->running = false;
  });
}
X11DesktopAgent::~X11DesktopAgent() { Stop(); }
bool X11DesktopAgent::Stop() {
  if (state_->thread.joinable()) {
    shutdown(state_->socket.fd, SHUT_RDWR);
    state_->thread.join();
  }
  return state_->active_on_exit;
}
bool X11DesktopAgent::Running() const { return state_->running; }
bool X11DesktopAgent::Online() const { return state_->online; }
bool X11DesktopAgent::Changed() { return state_->changed.exchange(false); }
bool X11DesktopAgent::Matches(const std::string& binding) const {
  return state_->binding == Digest(binding);
}
std::vector<std::string> X11DesktopAgent::Controllers() const {
  std::lock_guard lock(state_->mutex);
  return state_->ids;
}
void X11DesktopAgent::Disconnect(const std::string& id) {
  std::lock_guard lock(state_->mutex);
  const auto it = std::find(state_->ids.begin(), state_->ids.end(), id);
  if (it == state_->ids.end()) return;
  Report{Report::disconnect, static_cast<int>(it - state_->ids.begin()), 0, 0, state_->revision}
      .Send(state_->socket.fd);
}
void X11DesktopAgent::DisconnectAll() {
  std::lock_guard lock(state_->mutex);
  if (state_->revision) Report{Report::disconnect_all}.Send(state_->socket.fd);
}
void X11DesktopAgent::PublishLockPolicy(X11LockPolicy policy) {
  if (state_->sent_policy == policy) return;
  // Never write into the layout/buffer handshake before the first status.
  std::lock_guard lock(state_->mutex);
  if (!state_->revision) return;
  Report report{Report::lock_policy};
  report.policy = policy;
  report.Send(state_->socket.fd);
  state_->sent_policy = policy;
}
std::optional<X11LockRequest> X11DesktopAgent::TakeLockRequest() {
  std::lock_guard lock(state_->mutex);
  return std::exchange(state_->lock_request, std::nullopt);
}
bool X11DesktopAgent::CanLock(const X11LockRequest& request) const {
  std::lock_guard lock(state_->mutex);
  return Running() && state_->revision == request.revision && state_->ids.size() == 1 &&
         std::chrono::steady_clock::now() < request.deadline && state_->session.Active();
}
void X11DesktopAgent::ReplyLock(const X11LockRequest& request, bool accepted) {
  Report report{Report::lock_result};
  report.lock_token = request.token;
  report.lock_accepted = accepted;
  report.Send(state_->socket.fd);
}
std::shared_ptr<X11DesktopAgent> X11DesktopAgent::Attach(std::string binding) {
  Socket socket;
  if (binding.empty() || !DesktopSocket(socket, false)) return {};
  return std::shared_ptr<X11DesktopAgent>(
      new X11DesktopAgent(std::exchange(socket.fd, -1), std::move(binding)));
}

}  // namespace crossdesk
