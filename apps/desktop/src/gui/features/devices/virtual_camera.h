#ifndef _VIRTUAL_CAMERA_H_
#define _VIRTUAL_CAMERA_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace crossdesk {

class VirtualCameraBackend;

// Host-side CrossDesk Camera device shared by all sessions; one controller
// owns it at a time.
class VirtualCamera {
 public:
  VirtualCamera();
  ~VirtualCamera();
  VirtualCamera(const VirtualCamera&) = delete;
  VirtualCamera& operator=(const VirtualCamera&) = delete;

  // True when this host platform and OS can expose the device.
  static bool Available();

  bool Open();
  void Push(const uint8_t* nv12, size_t size, uint32_t width, uint32_t height);
  void Close();
  bool IsOpen() const;
  const std::string& error() const { return error_; }

 private:
  std::unique_ptr<VirtualCameraBackend> backend_;
  std::string error_;
};

}  // namespace crossdesk

#endif
