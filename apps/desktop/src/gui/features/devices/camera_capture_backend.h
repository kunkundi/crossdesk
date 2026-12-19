#ifndef _CAMERA_CAPTURE_BACKEND_H_
#define _CAMERA_CAPTURE_BACKEND_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace crossdesk {

// Platform capture backend owned by CameraCapture. Implementations run their
// own capture thread and retain only the newest queued frame.
class CameraCaptureBackend {
 public:
  using FrameCallback = std::function<void(
      const uint8_t* nv12, size_t size, uint32_t width, uint32_t height)>;

  virtual ~CameraCaptureBackend() = default;
  virtual bool Start(std::string* error) = 0;
  virtual bool Drain(const FrameCallback& send, std::string* error) = 0;
  virtual void Stop() = 0;
};

std::unique_ptr<CameraCaptureBackend> CreateCameraCaptureBackend();

}  // namespace crossdesk

#endif
