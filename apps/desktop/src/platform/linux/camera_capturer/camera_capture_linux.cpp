#include "features/devices/camera_capture_backend.h"

#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <libyuv.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace crossdesk {
namespace {

constexpr uint32_t kOutputWidth = 640;
constexpr uint32_t kOutputHeight = 480;
constexpr size_t kOutputFrameBytes =
    static_cast<size_t>(kOutputWidth) * kOutputHeight * 3 / 2;
constexpr uint32_t kMaxInputWidth = 1920;
constexpr uint32_t kMaxInputHeight = 1080;
constexpr uint32_t kPreferredBufferCount = 4;
constexpr int kMaxVideoNodes = 64;

struct MappedBuffer {
  void* start = nullptr;
  size_t length = 0;
};

struct Device {
  int fd = -1;
  v4l2_pix_format format{};
  std::vector<MappedBuffer> buffers;
  bool streaming = false;
};

bool IsUsablePixelFormat(uint32_t format) {
  return format == V4L2_PIX_FMT_NV12 || format == V4L2_PIX_FMT_YUYV ||
         format == V4L2_PIX_FMT_UYVY;
}

std::string ErrnoMessage(const std::string& what, int error) {
  return what + ": " + std::strerror(error);
}

bool ValidatePixelFormat(const v4l2_pix_format& format) {
  if (!IsUsablePixelFormat(format.pixelformat) || !format.width ||
      !format.height || (format.width & 1) || (format.height & 1) ||
      format.width < 16 || format.height < 16 ||
      format.width > kMaxInputWidth || format.height > kMaxInputHeight) {
    return false;
  }
  const size_t minimum_stride =
      format.pixelformat == V4L2_PIX_FMT_NV12 ? static_cast<size_t>(format.width)
                                              : static_cast<size_t>(format.width) * 2;
  const size_t stride = format.bytesperline
                            ? static_cast<size_t>(format.bytesperline)
                            : minimum_stride;
  if (stride < minimum_stride) return false;
  const size_t required =
      format.pixelformat == V4L2_PIX_FMT_NV12
          ? stride * format.height * 3 / 2
          : stride * format.height;
  return required > 0 && required <= (64u * 1024u * 1024u);
}

void UnmapBuffers(Device* device) {
  for (const auto& buffer : device->buffers) {
    if (buffer.start && buffer.start != MAP_FAILED)
      munmap(buffer.start, buffer.length);
  }
  device->buffers.clear();
}

void CloseDevice(Device* device) {
  if (!device || device->fd < 0) return;
  if (device->streaming) {
    v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    ioctl(device->fd, VIDIOC_STREAMOFF, &type);
    device->streaming = false;
  }
  UnmapBuffers(device);
  close(device->fd);
  device->fd = -1;
}

bool OpenDevice(Device* device, std::string* error) {
  bool found_node = false;
  std::string last_error;
  static const uint32_t kPreferredFormats[] = {
      V4L2_PIX_FMT_NV12,
      V4L2_PIX_FMT_YUYV,
      V4L2_PIX_FMT_UYVY,
  };

  for (int index = 0; index < kMaxVideoNodes; ++index) {
    char path[32];
    std::snprintf(path, sizeof(path), "/dev/video%d", index);
    const int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
      if (errno != ENOENT && errno != ENODEV && errno != ENXIO) {
        found_node = true;
        last_error = ErrnoMessage(std::string("Cannot open ") + path, errno);
      }
      continue;
    }
    found_node = true;

    v4l2_capability capability{};
    if (ioctl(fd, VIDIOC_QUERYCAP, &capability) < 0) {
      last_error = ErrnoMessage(std::string("Cannot query ") + path, errno);
      close(fd);
      continue;
    }
    const uint32_t capabilities =
        (capability.capabilities & V4L2_CAP_DEVICE_CAPS)
            ? capability.device_caps
            : capability.capabilities;
    if (!(capabilities & V4L2_CAP_VIDEO_CAPTURE) ||
        !(capabilities & V4L2_CAP_STREAMING)) {
      close(fd);
      continue;
    }

    std::vector<uint32_t> formats;
    for (uint32_t format_index = 0;; ++format_index) {
      v4l2_fmtdesc description{};
      description.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
      description.index = format_index;
      if (ioctl(fd, VIDIOC_ENUM_FMT, &description) < 0) break;
      formats.push_back(description.pixelformat);
    }

    Device candidate;
    candidate.fd = fd;
    bool configured = false;
    for (const uint32_t preferred : kPreferredFormats) {
      if (std::find(formats.begin(), formats.end(), preferred) == formats.end())
        continue;
    v4l2_format format{};
      format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
      format.fmt.pix.width = kOutputWidth;
      format.fmt.pix.height = kOutputHeight;
      format.fmt.pix.pixelformat = preferred;
      format.fmt.pix.field = V4L2_FIELD_NONE;
      if (ioctl(fd, VIDIOC_S_FMT, &format) < 0) continue;
      if (!ValidatePixelFormat(format.fmt.pix)) continue;
      candidate.format = format.fmt.pix;
      configured = true;
      break;
    }
    if (!configured) {
      last_error = std::string("Camera ") + path +
                   " does not provide NV12, YUYV or UYVY capture at a usable "
                   "resolution.";
      close(fd);
      continue;
    }
    const size_t source_stride =
        candidate.format.bytesperline
            ? static_cast<size_t>(candidate.format.bytesperline)
            : (candidate.format.pixelformat == V4L2_PIX_FMT_NV12
                   ? static_cast<size_t>(candidate.format.width)
                   : static_cast<size_t>(candidate.format.width) * 2);
    const size_t required_bytes =
        candidate.format.pixelformat == V4L2_PIX_FMT_NV12
            ? source_stride * candidate.format.height * 3 / 2
            : source_stride * candidate.format.height;

    v4l2_streamparm parameters{};
    parameters.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd, VIDIOC_G_PARM, &parameters) == 0) {
      parameters.parm.capture.timeperframe.numerator = 1;
      parameters.parm.capture.timeperframe.denominator = 30;
      ioctl(fd, VIDIOC_S_PARM, &parameters);
    }

    v4l2_requestbuffers request{};
    request.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    request.memory = V4L2_MEMORY_MMAP;
    request.count = kPreferredBufferCount;
    if (ioctl(fd, VIDIOC_REQBUFS, &request) < 0) {
      last_error = ErrnoMessage(std::string("Cannot allocate camera buffers on ") + path,
                                errno);
      close(fd);
      continue;
    }
    if (request.count < 2) {
      v4l2_requestbuffers release{};
      release.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
      release.memory = V4L2_MEMORY_MMAP;
      release.count = 0;
      ioctl(fd, VIDIOC_REQBUFS, &release);
      last_error = std::string("Camera ") + path + " provided too few buffers.";
      close(fd);
      continue;
    }

    bool buffers_ready = true;
    for (uint32_t buffer_index = 0; buffer_index < request.count; ++buffer_index) {
      v4l2_buffer buffer{};
      buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
      buffer.memory = V4L2_MEMORY_MMAP;
      buffer.index = buffer_index;
      if (ioctl(fd, VIDIOC_QUERYBUF, &buffer) < 0 || !buffer.length) {
        last_error = ErrnoMessage(std::string("Cannot query camera buffer on ") + path,
                                  errno);
        buffers_ready = false;
        break;
      }
      if (buffer.length < required_bytes) {
        last_error = std::string("Camera ") + path +
                     " provided a buffer smaller than its frame format.";
        buffers_ready = false;
        break;
      }
      void* start = mmap(nullptr, buffer.length, PROT_READ | PROT_WRITE, MAP_SHARED,
                         fd, buffer.m.offset);
      if (start == MAP_FAILED) {
        last_error = ErrnoMessage(std::string("Cannot map camera buffer on ") + path,
                                  errno);
        buffers_ready = false;
        break;
      }
      candidate.buffers.push_back({start, buffer.length});
    }
    if (!buffers_ready) {
      UnmapBuffers(&candidate);
      v4l2_requestbuffers release{};
      release.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
      release.memory = V4L2_MEMORY_MMAP;
      release.count = 0;
      ioctl(fd, VIDIOC_REQBUFS, &release);
      close(fd);
      continue;
    }

    for (uint32_t buffer_index = 0; buffer_index < candidate.buffers.size();
         ++buffer_index) {
      v4l2_buffer buffer{};
      buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
      buffer.memory = V4L2_MEMORY_MMAP;
      buffer.index = buffer_index;
      if (ioctl(fd, VIDIOC_QBUF, &buffer) < 0) {
        last_error = ErrnoMessage(std::string("Cannot queue camera buffer on ") + path,
                                  errno);
        buffers_ready = false;
        break;
      }
    }
    if (!buffers_ready) {
      UnmapBuffers(&candidate);
      v4l2_requestbuffers release{};
      release.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
      release.memory = V4L2_MEMORY_MMAP;
      release.count = 0;
      ioctl(fd, VIDIOC_REQBUFS, &release);
      close(fd);
      continue;
    }

    v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd, VIDIOC_STREAMON, &type) < 0) {
      last_error = ErrnoMessage(std::string("Cannot start camera stream on ") + path,
                                errno);
      UnmapBuffers(&candidate);
      v4l2_requestbuffers release{};
      release.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
      release.memory = V4L2_MEMORY_MMAP;
      release.count = 0;
      ioctl(fd, VIDIOC_REQBUFS, &release);
      close(fd);
      continue;
    }
    candidate.streaming = true;
    *device = std::move(candidate);
    return true;
  }

  if (error) {
    *error = !found_node
                 ? "No V4L2 camera was found."
                 : (last_error.empty() ? "No usable V4L2 camera was found."
                                       : last_error);
  }
  return false;
}

class LinuxCameraCaptureBackend final : public CameraCaptureBackend {
 public:
  ~LinuxCameraCaptureBackend() override { Stop(); }

  bool Start(std::string* error) override {
    Stop();
    {
      std::lock_guard lock(mutex_);
      error_.clear();
      opened_ = false;
      has_frame_ = false;
      latest_.clear();
    }
    running_.store(true);
    thread_ = std::thread([this] { Run(); });

    for (int attempt = 0; attempt < 200; ++attempt) {
      std::string failure;
      {
        std::lock_guard lock(mutex_);
        if (!error_.empty()) {
          failure = error_;
        } else if (opened_) {
          return true;
        } else if (!running_.load()) {
          failure = "Cannot open the default camera.";
        }
      }
      if (!failure.empty()) {
        running_.store(false);
        if (thread_.joinable()) thread_.join();
        if (error) *error = failure;
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    running_.store(false);
    if (thread_.joinable()) thread_.join();
    std::lock_guard lock(mutex_);
    if (error) *error = error_.empty() ? "The camera did not start in time." : error_;
    return false;
  }

  bool Drain(const FrameCallback& send, std::string* error) override {
    std::lock_guard lock(mutex_);
    if (!error_.empty()) {
      if (error) *error = error_;
      return false;
    }
    if (!has_frame_) return true;
    if (send) send(latest_.data(), latest_.size(), kOutputWidth, kOutputHeight);
    return true;
  }

  void Stop() override {
    running_.store(false);
    if (thread_.joinable()) thread_.join();
    std::lock_guard lock(mutex_);
    opened_ = false;
    has_frame_ = false;
    latest_.clear();
  }

 private:
  void SetError(const std::string& error) {
    std::lock_guard lock(mutex_);
    if (error_.empty()) error_ = error;
    opened_ = false;
  }

  void Run() {
    Device device;
    std::string error;
    if (!OpenDevice(&device, &error)) {
      SetError(error.empty() ? "Cannot open the default camera." : error);
      running_.store(false);
      return;
    }
    {
      std::lock_guard lock(mutex_);
      opened_ = true;
    }
    RunLoop(&device);
    CloseDevice(&device);
    std::lock_guard lock(mutex_);
    opened_ = false;
    running_.store(false);
  }

  void RunLoop(Device* device) {
    const v4l2_pix_format& format = device->format;
    const uint32_t source_width = format.width;
    const uint32_t source_height = format.height;
    const uint32_t fourcc = format.pixelformat;
    const size_t minimum_stride = fourcc == V4L2_PIX_FMT_NV12
                                      ? static_cast<size_t>(source_width)
                                      : static_cast<size_t>(source_width) * 2;
    const size_t stride = format.bytesperline
                              ? static_cast<size_t>(format.bytesperline)
                              : minimum_stride;
    const size_t required = fourcc == V4L2_PIX_FMT_NV12
                                ? stride * source_height * 3 / 2
                                : stride * source_height;
    const bool direct_nv12 = fourcc == V4L2_PIX_FMT_NV12 &&
                             source_width == kOutputWidth &&
                             source_height == kOutputHeight &&
                             stride == kOutputWidth;
    const size_t i420_size =
        static_cast<size_t>(source_width) * source_height * 3 / 2;
    std::vector<uint8_t> i420_source(i420_size);
    std::vector<uint8_t> i420_scaled(kOutputFrameBytes);
    std::vector<uint8_t> scratch(kOutputFrameBytes);

    while (running_.load()) {
      pollfd descriptor{};
      descriptor.fd = device->fd;
      descriptor.events = POLLIN;
      const int ready = poll(&descriptor, 1, 50);
      if (ready < 0) {
        if (errno == EINTR) continue;
        SetError(ErrnoMessage("Camera capture failed", errno));
        running_.store(false);
        break;
      }
      if (ready == 0) continue;
      if (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) {
        SetError("The camera was disconnected.");
        running_.store(false);
        break;
      }
      if (!(descriptor.revents & POLLIN)) continue;

      v4l2_buffer buffer{};
      buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
      buffer.memory = V4L2_MEMORY_MMAP;
      if (ioctl(device->fd, VIDIOC_DQBUF, &buffer) < 0) {
        if (errno == EAGAIN || errno == EINTR) continue;
        SetError(ErrnoMessage("Camera capture failed", errno));
        running_.store(false);
        break;
      }
      if (buffer.index >= device->buffers.size()) {
        SetError("Camera returned an invalid buffer.");
        running_.store(false);
        break;
      }

      bool converted = true;
      if (!(buffer.flags & V4L2_BUF_FLAG_ERROR)) {
        const MappedBuffer& mapped = device->buffers[buffer.index];
      if (mapped.length < required) {
        SetError("Camera returned a short frame.");
          converted = false;
        } else {
          converted = ConvertFrame(
              static_cast<const uint8_t*>(mapped.start), stride, fourcc,
              source_width, source_height, direct_nv12, i420_source,
              i420_scaled, scratch);
        }
      }

      if (ioctl(device->fd, VIDIOC_QBUF, &buffer) < 0) {
        SetError(ErrnoMessage("Cannot return camera buffer", errno));
        running_.store(false);
        break;
      }
      if (!converted) {
        running_.store(false);
        break;
      }
      if (!running_.load()) break;
    }
  }

  bool ConvertFrame(const uint8_t* source, size_t stride, uint32_t fourcc,
                    uint32_t source_width, uint32_t source_height,
                    bool direct_nv12, std::vector<uint8_t>& i420_source,
                    std::vector<uint8_t>& i420_scaled,
                    std::vector<uint8_t>& destination) {
    const size_t y_bytes =
        static_cast<size_t>(source_width) * source_height;
    if (direct_nv12) {
      std::memcpy(destination.data(), source, kOutputFrameBytes);
      std::lock_guard lock(mutex_);
      latest_ = destination;
      has_frame_ = true;
      return true;
    }

    int result = -1;
    if (fourcc == V4L2_PIX_FMT_NV12) {
      result = libyuv::NV12ToI420(
          source, static_cast<int>(stride),
          source + stride * source_height, static_cast<int>(stride),
          i420_source.data(), static_cast<int>(source_width),
          i420_source.data() + y_bytes, static_cast<int>(source_width / 2),
          i420_source.data() + y_bytes + y_bytes / 4,
          static_cast<int>(source_width / 2), static_cast<int>(source_width),
          static_cast<int>(source_height));
    } else if (fourcc == V4L2_PIX_FMT_YUYV) {
      result = libyuv::YUY2ToI420(
          source, static_cast<int>(stride), i420_source.data(),
          static_cast<int>(source_width), i420_source.data() + y_bytes,
          static_cast<int>(source_width / 2),
          i420_source.data() + y_bytes + y_bytes / 4,
          static_cast<int>(source_width / 2), static_cast<int>(source_width),
          static_cast<int>(source_height));
    } else if (fourcc == V4L2_PIX_FMT_UYVY) {
      result = libyuv::UYVYToI420(
          source, static_cast<int>(stride), i420_source.data(),
          static_cast<int>(source_width), i420_source.data() + y_bytes,
          static_cast<int>(source_width / 2),
          i420_source.data() + y_bytes + y_bytes / 4,
          static_cast<int>(source_width / 2), static_cast<int>(source_width),
          static_cast<int>(source_height));
    }
    if (result != 0) {
      SetError("Cannot convert the camera frame format.");
      return false;
    }

    const uint8_t* scaled_y = i420_source.data();
    const uint8_t* scaled_u = i420_source.data() + y_bytes;
    const uint8_t* scaled_v = i420_source.data() + y_bytes + y_bytes / 4;
    int scaled_stride_y = static_cast<int>(source_width);
    int scaled_stride_uv = static_cast<int>(source_width / 2);
    if (source_width != kOutputWidth || source_height != kOutputHeight) {
      const size_t output_y_bytes =
          static_cast<size_t>(kOutputWidth) * kOutputHeight;
      result = libyuv::I420Scale(
          i420_source.data(), static_cast<int>(source_width),
          i420_source.data() + y_bytes, static_cast<int>(source_width / 2),
          i420_source.data() + y_bytes + y_bytes / 4,
          static_cast<int>(source_width / 2), static_cast<int>(source_width),
          static_cast<int>(source_height), i420_scaled.data(),
          static_cast<int>(kOutputWidth),
          i420_scaled.data() + output_y_bytes,
          static_cast<int>(kOutputWidth / 2),
          i420_scaled.data() + output_y_bytes + output_y_bytes / 4,
          static_cast<int>(kOutputWidth / 2), static_cast<int>(kOutputWidth),
          static_cast<int>(kOutputHeight), libyuv::kFilterBilinear);
      if (result != 0) {
        SetError("Cannot scale the camera frame.");
        return false;
      }
      scaled_y = i420_scaled.data();
      scaled_u = i420_scaled.data() + output_y_bytes;
      scaled_v = i420_scaled.data() + output_y_bytes + output_y_bytes / 4;
      scaled_stride_y = static_cast<int>(kOutputWidth);
      scaled_stride_uv = static_cast<int>(kOutputWidth / 2);
    }

    result = libyuv::I420ToNV12(
        scaled_y, scaled_stride_y, scaled_u, scaled_stride_uv, scaled_v,
        scaled_stride_uv, destination.data(), static_cast<int>(kOutputWidth),
        destination.data() + static_cast<size_t>(kOutputWidth) * kOutputHeight,
        static_cast<int>(kOutputWidth), static_cast<int>(kOutputWidth),
        static_cast<int>(kOutputHeight));
    if (result != 0) {
      SetError("Cannot produce the camera frame.");
      return false;
    }
    std::lock_guard lock(mutex_);
    latest_ = destination;
    has_frame_ = true;
    return true;
  }

  std::thread thread_;
  std::atomic<bool> running_{false};
  std::mutex mutex_;
  std::vector<uint8_t> latest_;
  bool opened_ = false;
  bool has_frame_ = false;
  std::string error_;
};

}  // namespace

std::unique_ptr<CameraCaptureBackend> CreateCameraCaptureBackend() {
  return std::make_unique<LinuxCameraCaptureBackend>();
}

}  // namespace crossdesk
