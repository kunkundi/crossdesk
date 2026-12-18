/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-18
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CAMERA_FRAMES_H_
#define _CAMERA_FRAMES_H_

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>

namespace crossdesk::mobile_controller {

// Mirrors the receiver's camera frame validation in the desktop host.
inline constexpr uint32_t kMaxCameraDimension = 4096;
inline constexpr size_t kMaxCameraFrameBytes = 16 * 1024 * 1024;

struct CameraFrame {
  std::vector<uint8_t> nv12;
  uint32_t width = 0;
  uint32_t height = 0;
  uint64_t captured_us = 0;
};

// The Camera2 thread only copies the newest packed NV12 frame into a single
// bounded slot. The peer executor takes or overwrites it; nothing queues behind
// a slow sender.
class CameraFrames {
 public:
  bool Push(const void* nv12, size_t bytes, uint32_t width, uint32_t height,
            uint64_t captured_us) {
    if (!nv12 || !width || !height || (width & 1u) || (height & 1u) ||
        width > kMaxCameraDimension || height > kMaxCameraDimension)
      return false;
    const size_t expected = static_cast<size_t>(width) * height * 3 / 2;
    if (bytes != expected || bytes > kMaxCameraFrameBytes) return false;
    std::lock_guard lock(mutex_);
    slot_.nv12.resize(bytes);
    std::memcpy(slot_.nv12.data(), nv12, bytes);
    slot_.width = width;
    slot_.height = height;
    slot_.captured_us = captured_us;
    fresh_ = true;
    return true;
  }

  // Swaps the latest frame into |out| and leaves its previous storage in the
  // slot so steady-state capture and send reuse both allocations.
  bool Take(CameraFrame& out) {
    std::lock_guard lock(mutex_);
    if (!fresh_) return false;
    std::swap(out.nv12, slot_.nv12);
    std::swap(out.width, slot_.width);
    std::swap(out.height, slot_.height);
    std::swap(out.captured_us, slot_.captured_us);
    fresh_ = false;
    return true;
  }

  void Clear() {
    std::lock_guard lock(mutex_);
    fresh_ = false;
    std::vector<uint8_t>().swap(slot_.nv12);
    slot_.width = 0;
    slot_.height = 0;
    slot_.captured_us = 0;
  }

 private:
  std::mutex mutex_;
  CameraFrame slot_;
  bool fresh_ = false;
};

}  // namespace crossdesk::mobile_controller

#endif
