#include "cli/device_cli.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <thread>

namespace crossdesk::device_cli {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

struct ScopedFd {
  explicit ScopedFd(int fd) : value(fd) {}
  ~ScopedFd() {
    if (value >= 0) close(value);
  }
  ScopedFd(const ScopedFd&) = delete;
  ScopedFd& operator=(const ScopedFd&) = delete;
  const int value;
};

// Abstract sockets share the per-UID scope of the client lock even when the
// GUI, headless supervisor and CLI have different display or runtime directories.
struct Endpoint {
  sockaddr_un address{};
  socklen_t size;

  Endpoint() {
    address.sun_family = AF_UNIX;
    const auto name = "CrossDesk.Device.v1." + std::to_string(geteuid());
    std::memcpy(address.sun_path + 1, name.data(), name.size());
    size = offsetof(sockaddr_un, sun_path) + 1 + name.size();
  }
};

int OpenSocket() { return socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0); }

// An abstract name has no filesystem permissions. Check both ends, in
// particular the listener before forwarding a password to it.
bool TrustedPeer(int fd) {
  ucred peer{};
  socklen_t size = sizeof(peer);
  if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) != 0 || size != sizeof(peer) ||
      peer.uid != geteuid() || peer.pid <= 0)
    return false;
  struct stat self{}, other{};
  const auto path = "/proc/" + std::to_string(peer.pid) + "/exe";
  return stat("/proc/self/exe", &self) == 0 && stat(path.c_str(), &other) == 0 &&
         self.st_dev == other.st_dev && self.st_ino == other.st_ino;
}

bool SendPacket(int fd, const std::string& message) {
  ssize_t n;
  do {
    n = send(fd, message.data(), message.size(), MSG_NOSIGNAL);
  } while (n < 0 && errno == EINTR);
  return n == static_cast<ssize_t>(message.size());
}
}  // namespace

int Run(int argc, char* argv[]) {
  // Keep application and MiniRTC logs off the caller's JSON stream, including
  // logs flushed by static destructors after Run returns.
  const ScopedFd output(fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3));
  if (output.value < 0) return static_cast<int>(Code::Internal);
  const ScopedFd sink(open("/dev/null", O_WRONLY | O_CLOEXEC));
  Result result{Code::Internal};
  try {
    if (sink.value >= 0 && dup2(sink.value, STDOUT_FILENO) >= 0) result = Dispatch(argc, argv);
  } catch (...) {
    result = {Code::Internal};
  }
  const auto line = result.Encode() + "\n";
  for (size_t offset = 0; offset < line.size();) {
    const auto n = write(output.value, line.data() + offset, line.size() - offset);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return static_cast<int>(Code::Internal);
    offset += n;
  }
  return static_cast<int>(result.code);
}

Result Forward(const Command& command, bool /*machine*/) {
  Endpoint endpoint;
  const auto deadline = Clock::now() + kConnectTimeout;
  for (;;) {
    const ScopedFd fd(OpenSocket());
    if (fd.value < 0) return {Code::Unavailable};
    if (connect(fd.value, reinterpret_cast<sockaddr*>(&endpoint.address), endpoint.size) != 0) {
      const int error = errno;
      if (error == EACCES || error == EPERM) return {Code::Access};
      if (error != ECONNREFUSED && error != EAGAIN) return {Code::Unavailable};
      if (Clock::now() >= deadline) return {error == EAGAIN ? Code::Busy : Code::Unavailable};
      std::this_thread::sleep_for(40ms);
      continue;
    }
    if (!TrustedPeer(fd.value)) return {Code::Access};
    if (!SendPacket(fd.value, command.Encode())) return {Code::Unavailable};
    const auto until = Clock::now() + kReplyTimeout;
    pollfd event{fd.value, POLLIN, 0};
    for (;;) {
      const auto left = std::chrono::ceil<std::chrono::milliseconds>(until - Clock::now());
      if (left <= 0ms) return {Code::Timeout};
      const int ready = poll(&event, 1, static_cast<int>(left.count()));
      if (ready < 0 && errno == EINTR) continue;
      if (!ready) return {Code::Timeout};
      if (ready < 0 || !(event.revents & POLLIN)) return {Code::Unavailable};
      char reply[kMaxMessage];
      const auto n = recv(fd.value, reply, sizeof(reply), MSG_TRUNC);
      if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
      if (n <= 0 || n > static_cast<ssize_t>(sizeof(reply))) return {Code::Unavailable};
      return Result::Decode({reply, static_cast<size_t>(n)});
    }
  }
}

Listener::Listener(bool /*machine*/) {
  Endpoint endpoint;
  socket_ = OpenSocket();
  if (socket_ < 0) return;
  if (bind(socket_, reinterpret_cast<sockaddr*>(&endpoint.address), endpoint.size) != 0 ||
      listen(socket_, 1) != 0) {
    close(socket_);
    socket_ = -1;
  }
}

Listener::~Listener() {
  if (client_ >= 0) close(client_);
  if (socket_ >= 0) close(socket_);
}

std::optional<Command> Listener::Poll() {
  if (socket_ < 0) return {};
  if (client_ < 0) {
    client_ = accept4(socket_, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (client_ < 0) return {};
    if (!TrustedPeer(client_)) {
      close(client_);
      client_ = -1;
      return {};
    }
    deadline_ = Clock::now() + kConnectTimeout;
  }
  char buffer[kMaxMessage];
  const auto n = recv(client_, buffer, sizeof(buffer), MSG_TRUNC);
  if (n < 0 && (errno == EAGAIN || errno == EINTR) && Clock::now() < deadline_) return {};
  if (n > 0 && n <= static_cast<ssize_t>(sizeof(buffer))) {
    if (auto command = Command::Decode({buffer, static_cast<size_t>(n)})) return command;
  }
  Reply({Code::Invalid});
  return {};
}

void Listener::Reply(const Result& result) {
  if (client_ < 0) return;
  SendPacket(client_, result.Encode());
  close(client_);
  client_ = -1;
}

}  // namespace crossdesk::device_cli
