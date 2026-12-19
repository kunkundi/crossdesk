#ifndef _CAMERA_CAPTURE_H_
#define _CAMERA_CAPTURE_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace crossdesk {

class CameraCaptureBackend;

// Controller-side default camera capture. Polled by the UI thread; callback
// frames are packed NV12 and valid only for the duration of the callback.
class CameraCapture {
 public:
  using FrameCallback = std::function<void(
      const uint8_t* nv12, size_t size, uint32_t width, uint32_t height)>;

  CameraCapture();
  ~CameraCapture();
  CameraCapture(const CameraCapture&) = delete;
  CameraCapture& operator=(const CameraCapture&) = delete;

  bool Start();
  bool Drain(const FrameCallback& send);
  void Stop();
  const std::string& error() const { return error_; }

 private:
  std::unique_ptr<CameraCaptureBackend> backend_;
  bool started_ = false;
  std::string error_;
};

}  // namespace crossdesk

#endif
