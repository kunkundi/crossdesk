#include "features/devices/virtual_camera.h"

#include <utility>

#include "features/devices/virtual_camera_backend.h"

namespace crossdesk {

#if defined(_WIN32) || defined(__APPLE__)
bool PlatformVirtualCameraAvailable();
#endif

#if !defined(_WIN32) && !defined(__APPLE__)
std::unique_ptr<VirtualCameraBackend> CreateVirtualCameraBackend() {
  return nullptr;
}
#endif

VirtualCamera::VirtualCamera() = default;

VirtualCamera::~VirtualCamera() { Close(); }

bool VirtualCamera::Available() {
#if defined(_WIN32) || defined(__APPLE__)
  return PlatformVirtualCameraAvailable();
#else
  return false;
#endif
}

bool VirtualCamera::Open() {
  error_.clear();
  if (backend_ && backend_->IsOpen()) return true;
  if (!backend_) backend_ = CreateVirtualCameraBackend();
  if (!backend_) {
    error_ = "The virtual camera is unavailable on this host.";
    return false;
  }
  std::string error;
  if (!backend_->Open(&error)) {
    error_ = error.empty() ? "Cannot start the virtual camera." : error;
    backend_.reset();
    return false;
  }
  return true;
}

void VirtualCamera::Push(const uint8_t* nv12, size_t size, uint32_t width,
                         uint32_t height) {
  if (!backend_ || !nv12 || !size || !width || !height) return;
  backend_->Push(nv12, size, width, height, 0);
}

void VirtualCamera::Close() {
  if (!backend_) return;
  backend_->Close();
  backend_.reset();
}

bool VirtualCamera::IsOpen() const {
  return backend_ && backend_->IsOpen();
}

}  // namespace crossdesk