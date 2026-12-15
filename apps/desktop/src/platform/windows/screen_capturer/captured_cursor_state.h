/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-16
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CAPTURED_CURSOR_STATE_H_
#define _CAPTURED_CURSOR_STATE_H_

#include <atomic>
#include <mutex>
#include <unordered_set>

namespace crossdesk {

// Metadata belongs to the frame callback, not to the requested capture mode.
// WGC's DLL adapter copies its frame metadata into this executable-local scope.
struct CapturedFrameMetadata {
  bool cursor_embedded = false;
  bool repeated = false;
  const char* capture_method = "";
};

inline thread_local CapturedFrameMetadata current_capture_frame;

class CapturedFrameScope {
 public:
  explicit CapturedFrameScope(CapturedFrameMetadata metadata)
      : previous_(current_capture_frame) {
    current_capture_frame = metadata;
  }
  ~CapturedFrameScope() { current_capture_frame = previous_; }
  CapturedFrameScope(const CapturedFrameScope&) = delete;
  CapturedFrameScope& operator=(const CapturedFrameScope&) = delete;

 private:
  CapturedFrameMetadata previous_;
};

class CapturedCursorState {
 public:
  void Update(bool embedded, void* monitor) {
    embedded_monitor_.store(embedded ? monitor : nullptr,
                            std::memory_order_relaxed);
  }
  void Reset() { Update(false, nullptr); }
  void UpdateIndependent(bool embedded, void* monitor) {
    std::lock_guard lock(independent_mutex_);
    if (embedded) independent_.insert(monitor);
    else independent_.erase(monitor);
  }
  bool IsEmbedded(void* monitor) const {
    if (!monitor) return false;
    if (embedded_monitor_.load(std::memory_order_relaxed) == monitor) return true;
    std::lock_guard lock(independent_mutex_);
    return independent_.find(monitor) != independent_.end();
  }

 private:
  std::atomic<void*> embedded_monitor_{nullptr};
  mutable std::mutex independent_mutex_;
  std::unordered_set<void*> independent_;
};

inline CapturedCursorState& SharedCapturedCursorState() {
  static CapturedCursorState state;
  return state;
}

}  // namespace crossdesk

#endif
