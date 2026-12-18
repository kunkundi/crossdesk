#include <memory>

#include "features/devices/virtual_camera_backend.h"

namespace crossdesk {

// TODO(camera-mapping): replaced by the Windows 11 Media Foundation virtual
// camera backend in the following commit.
bool PlatformVirtualCameraAvailable() { return false; }

std::unique_ptr<VirtualCameraBackend> CreateVirtualCameraBackend() {
  return nullptr;
}

}  // namespace crossdesk
