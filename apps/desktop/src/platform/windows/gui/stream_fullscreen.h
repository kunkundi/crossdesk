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
  template <typename Component>
  void Set(Component& component, bool fullscreen) {
    auto& window = component.window();
    if (!fullscreen)
      component.set_fullscreen_top_padding(Update(window.win32_hwnd(), false));
    window.set_fullscreen(fullscreen);
    if (fullscreen)
      component.set_fullscreen_top_padding(Update(window.win32_hwnd(), true));
  }

  // Returns true when the first physical row of the client area is clipped.
  bool Update(HWND window, bool fullscreen);

 private:
  HWND clipped_window_ = nullptr;
  RECT clipped_bounds_{};
};

}  // namespace crossdesk

#endif
