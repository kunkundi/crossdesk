#ifndef _VIRTUAL_CAMERA_BACKEND_H_
#define _VIRTUAL_CAMERA_BACKEND_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace crossdesk {

// Host-side virtual camera sink. Open publishes the CrossDesk Camera device
// for the current user session; Push accepts one packed NV12 frame.
class VirtualCameraBackend {
 public:
  virtual ~VirtualCameraBackend() = default;
  virtual bool Open(std::string* error) = 0;
  virtual void Push(const uint8_t* nv12, size_t size, uint32_t width,
                    uint32_t height, uint64_t timestamp_us) = 0;
  virtual void Close() = 0;
  virtual bool IsOpen() const = 0;
};

std::unique_ptr<VirtualCameraBackend> CreateVirtualCameraBackend();

}  // namespace crossdesk

#endif
