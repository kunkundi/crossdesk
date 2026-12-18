#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "features/devices/virtual_camera_backend.h"
#include "nv12_scaler.h"
#include "platform/windows/virtual_camera/vcam_protocol.h"

namespace crossdesk {
bool PlatformVirtualCameraAvailable();

namespace {

constexpr uint32_t kWidth = vcam::kWireWidth;
constexpr uint32_t kHeight = vcam::kWireHeight;
constexpr size_t kNv12Bytes = vcam::kWireFrameBytes;
constexpr size_t kBlackBytes = kNv12Bytes;

std::string SocketPath() {
  return "/tmp/crossdesk-vcam-" + std::to_string(getuid()) + ".sock";
}

bool PluginInstalled() {
  const char* path =
      "/Library/CoreMediaIO/Plug-Ins/DAL/CrossDeskCamera.plugin/Contents/MacOS/CrossDeskCamera";
  return access(path, X_OK) == 0;
}

bool SendAll(int fd, const void* data, size_t bytes) {
  const auto* cursor = static_cast<const uint8_t*>(data);
  size_t done = 0;
  while (done < bytes) {
    const ssize_t sent = send(fd, cursor + done, bytes - done, 0);
    if (sent > 0) {
      done += static_cast<size_t>(sent);
      continue;
    }
    if (sent < 0 && errno == EINTR) continue;
    return false;
  }
  return true;
}

class UnixVirtualCameraBackend final : public VirtualCameraBackend {
 public:
  ~UnixVirtualCameraBackend() override { Close(); }

  bool Open(std::string* error) override {
    if (open_) return true;
    if (!PluginInstalled()) {
      SetError(error, "The CrossDesk virtual camera plugin is not installed.");
      return false;
    }
    path_ = SocketPath();
    if (path_.size() >= sizeof(sockaddr_un{}.sun_path)) {
      SetError(error, "The CrossDesk virtual camera socket path is too long.");
      return false;
    }
    ::unlink(path_.c_str());
    listen_fd_ = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
      SetError(error, std::string("Cannot create the CrossDesk virtual camera socket: ") +
                          std::strerror(errno));
      return false;
    }
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::strncpy(address.sun_path, path_.c_str(), sizeof(address.sun_path) - 1);
    if (bind(listen_fd_, reinterpret_cast<sockaddr*>(&address),
             sizeof(address)) != 0 ||
        listen(listen_fd_, 8) != 0) {
      const std::string reason = std::strerror(errno);
      ::close(listen_fd_);
      listen_fd_ = -1;
      ::unlink(path_.c_str());
      SetError(error, "Cannot listen on the CrossDesk virtual camera socket: " +
                          reason);
      return false;
    }
    ::chmod(path_.c_str(), 0600);
    {
      std::lock_guard lock(latest_mutex_);
      latest_ = std::make_shared<Frame>();
      latest_->bytes.assign(kBlackBytes, 0);
      for (size_t i = 0; i < size_t(kWidth) * kHeight; ++i)
        latest_->bytes[i] = 16;
      for (size_t i = size_t(kWidth) * kHeight; i < latest_->bytes.size(); ++i)
        latest_->bytes[i] = 128;
    }
    running_.store(true);
    open_ = true;
    accept_thread_ = std::thread([this] { AcceptLoop(); });
    return true;
  }

  void Push(const uint8_t* nv12, size_t size, uint32_t width, uint32_t height,
            uint64_t timestamp_us) override {
    std::lock_guard push_lock(push_mutex_);
    if (!open_ || !nv12 || !width || !height || (width & 1) || (height & 1))
      return;
    const size_t expected = size_t(width) * height * 3 / 2;
    if (size != expected) return;
    auto frame = std::make_shared<Frame>();
    frame->bytes.resize(kNv12Bytes);
    if (width == kWidth && height == kHeight) {
      std::memcpy(frame->bytes.data(), nv12, kNv12Bytes);
    } else {
      const uint8_t* y = nv12;
      const uint8_t* uv = nv12 + size_t(width) * height;
      uint8_t* dst_y = frame->bytes.data();
      uint8_t* dst_uv = frame->bytes.data() + size_t(kWidth) * kHeight;
      if (ScaleNv12ViaI420(y, int(width), uv, int(width), int(width),
                           int(height), dst_y, int(kWidth), dst_uv, int(kWidth),
                           int(kWidth), int(kHeight),
                           libyuv::kFilterBilinear, &scale_scratch_) != 0)
        return;
    }
    if (timestamp_us == 0) {
      const auto now = std::chrono::steady_clock::now().time_since_epoch();
      timestamp_us = static_cast<uint64_t>(
          std::chrono::duration_cast<std::chrono::microseconds>(now).count());
    }
    frame->timestamp_us = timestamp_us;
    frame->sequence = ++next_sequence_;
    std::lock_guard lock(latest_mutex_);
    latest_ = std::move(frame);
  }

  void Close() override {
    if (!open_ && listen_fd_ < 0) return;
    open_ = false;
    running_.store(false);
    if (accept_thread_.joinable()) accept_thread_.join();
    if (listen_fd_ >= 0) {
      ::close(listen_fd_);
      listen_fd_ = -1;
    }
    std::vector<std::thread> clients;
    {
      std::lock_guard lock(clients_mutex_);
      clients.swap(client_threads_);
    }
    for (auto& client : clients) {
      if (client.joinable()) client.join();
    }
    if (!path_.empty()) {
      ::unlink(path_.c_str());
      path_.clear();
    }
    std::lock_guard lock(latest_mutex_);
    latest_.reset();
  }

  bool IsOpen() const override { return open_; }

 private:
  struct Frame {
    std::vector<uint8_t> bytes;
    uint32_t sequence = 0;
    uint64_t timestamp_us = 0;
  };

  static void SetError(std::string* error, const std::string& message) {
    if (error) *error = message;
  }

  void AcceptLoop() {
    while (running_.load()) {
      pollfd descriptor{};
      descriptor.fd = listen_fd_;
      descriptor.events = POLLIN;
      const int ready = ::poll(&descriptor, 1, 200);
      if (ready <= 0) continue;
      if (!(descriptor.revents & POLLIN)) continue;
      const int client_fd = ::accept(listen_fd_, nullptr, nullptr);
      if (client_fd < 0) continue;
      timeval send_timeout{0, 500 * 1000};
      setsockopt(client_fd, SOL_SOCKET, SO_SNDTIMEO, &send_timeout,
                 sizeof(send_timeout));
#ifdef SO_NOSIGPIPE
      const int one = 1;
      setsockopt(client_fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
      std::lock_guard lock(clients_mutex_);
      client_threads_.emplace_back(
          [this, client_fd] { ServeClient(client_fd); });
    }
  }

  void ServeClient(int fd) {
    while (running_.load()) {
      uint32_t request = 0;
      uint8_t* cursor = reinterpret_cast<uint8_t*>(&request);
      size_t done = 0;
      while (done < sizeof(request) && running_.load()) {
        const ssize_t got =
            ::recv(fd, cursor + done, sizeof(request) - done, 0);
        if (got > 0) {
          done += static_cast<size_t>(got);
          continue;
        }
        if (got < 0 && errno == EINTR) continue;
        if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        ::close(fd);
        return;
      }
      if (done != sizeof(request) || request != vcam::kMagicRequest) break;
      std::shared_ptr<Frame> frame;
      {
        std::lock_guard lock(latest_mutex_);
        frame = latest_;
      }
      if (!frame) break;
      vcam::FrameHeader header{};
      header.magic = vcam::kMagicFrame;
      header.version = vcam::kProtocolVersion;
      header.flags = vcam::kFlagFrameValid | vcam::kFlagNewFrame;
      header.fourcc = vcam::kFourccNV12;
      header.width = kWidth;
      header.height = kHeight;
      header.stride = kWidth;
      header.fps_num = vcam::kWireFpsNum;
      header.fps_den = vcam::kWireFpsDen;
      header.byte_length = static_cast<uint32_t>(frame->bytes.size());
      header.sequence = frame->sequence;
      header.timestamp_qpc = frame->timestamp_us;
      header.timestamp_us = frame->timestamp_us;
      if (!SendAll(fd, &header, sizeof(header)) ||
          !SendAll(fd, frame->bytes.data(), frame->bytes.size())) {
        ::close(fd);
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ::close(fd);
  }

  bool open_ = false;
  std::atomic<bool> running_{false};
  std::string path_;
  int listen_fd_ = -1;
  std::thread accept_thread_;
  std::mutex clients_mutex_;
  std::vector<std::thread> client_threads_;
  std::mutex push_mutex_;
  std::mutex latest_mutex_;
  std::shared_ptr<Frame> latest_;
  uint32_t next_sequence_ = 0;
  std::vector<uint8_t> scale_scratch_;
};

}  // namespace

bool PlatformVirtualCameraAvailable() { return PluginInstalled(); }

std::unique_ptr<VirtualCameraBackend> CreateVirtualCameraBackend() {
  if (!PlatformVirtualCameraAvailable()) return nullptr;
  return std::make_unique<UnixVirtualCameraBackend>();
}

}  // namespace crossdesk