/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-05
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _STREAM_FULLSCREEN_H_
#define _STREAM_FULLSCREEN_H_

#include <windows.h>

namespace crossdesk {

class WindowsStreamFullscreen {
 public:
  // Returns true when the first physical row of the client area is clipped.
  bool Update(HWND window, bool fullscreen);

 private:
  HWND clipped_window_ = nullptr;
  RECT clipped_bounds_{};
};

}  // namespace crossdesk

#endif
