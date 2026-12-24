/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-24
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _EVDI_FRAMES_H_
#define _EVDI_FRAMES_H_

#include <atomic>
#include <thread>

#include "evdi_mode.h"

namespace crossdesk::evdi {

// Runtime ABI of libevdi.so.1 (1.14+). Keep the desktop usable without
// installing EVDI headers or linking the library on non-EVDI machines.
struct Device;
struct FrameApi {
  struct Mode {
    int width, height, refresh, bits;
    unsigned format;
  };
  struct Rect { int x1, y1, x2, y2; };
  struct Buffer {
    int id;
    void* data;
    int width, height, stride;
    Rect* rects;
    int count;
  };
  struct CursorSet;
  struct CursorMove;
  struct Ddcci;
  struct Events {
    void (*power)(int, void*);
    void (*mode)(Mode, void*);
    void (*ready)(int, void*);
    void (*crtc)(int, void*);
    void (*cursor_set)(CursorSet, void*);
    void (*cursor_move)(CursorMove, void*);
    void (*ddcci)(Ddcci, void*);
    void* user;
  };
  void (*connect)(Device*, const unsigned char*, unsigned, uint32_t, uint32_t);
  void (*disconnect)(Device*);
  void (*register_buffer)(Device*, Buffer);
  void (*unregister_buffer)(Device*, int);
  bool (*request_update)(Device*, int);
  void (*grab_pixels)(Device*, Rect*, int*);
  void (*handle_events)(Device*, Events*);
};

// Only this worker touches the connected libevdi handle. In particular it
// must be able to finish a flip while Xorg is blocking a RandR caller.
class FramePump {
 public:
  ~FramePump() { Stop(); }
  bool Start(FrameApi api, Device* device, int fd, const Edid& edid);
  void Stop();
  const char* Check();
  bool HasFrame(DisplayResolution size) const { return frame_.load() == size; }

 private:
  const char* Process(const FrameApi& api, Device* device, int fd);
  std::thread worker_;
  std::atomic<bool> stop_{false};
  std::atomic<const char*> error_{nullptr};
  std::atomic<int64_t> last_check_{0};
  std::atomic<DisplayResolution> frame_{DisplayResolution{}};
};

}  // namespace crossdesk::evdi

#endif
