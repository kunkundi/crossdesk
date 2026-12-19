#include "features/devices/camera_capture.h"

#include <utility>

#include "features/devices/camera_capture_backend.h"

namespace crossdesk {

#if !defined(_WIN32) && !defined(CROSSDESK_HAS_LINUX_CAMERA)
std::unique_ptr<CameraCaptureBackend> CreateCameraCaptureBackend() {
  return nullptr;
}
#endif

CameraCapture::CameraCapture() = default;

CameraCapture::~CameraCapture() { Stop(); }

bool CameraCapture::Start() {
  error_.clear();
  if (started_) return true;
  if (!backend_) backend_ = CreateCameraCaptureBackend();
  if (!backend_) {
    error_ = "Camera capture is unavailable on this platform.";
    return false;
  }
  std::string error;
  if (!backend_->Start(&error)) {
    error_ = error.empty() ? "Cannot open the default camera." : error;
    backend_.reset();
    return false;
  }
  started_ = true;
  return true;
}

bool CameraCapture::Drain(const FrameCallback& send) {
  if (!started_ || !backend_) return true;
  std::string error;
  if (backend_->Drain(send, &error)) return true;
  error_ = error.empty() ? "The camera stopped unexpectedly." : error;
  Stop();
  return false;
}

void CameraCapture::Stop() {
  started_ = false;
  if (backend_) {
    backend_->Stop();
    backend_.reset();
  }
}

}  // namespace crossdesk
