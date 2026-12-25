/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-25
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MAC_WINDOW_LAYOUT_H_
#define _MAC_WINDOW_LAYOUT_H_

#include <CoreGraphics/CoreGraphics.h>

#include <memory>
#include <optional>

namespace crossdesk {

// Frames are in global, top-left desktop points, including the title bar.
class MacWindowLayout {
 public:
  // Called on the UI thread. Leave the display request queued during AX discovery.
  bool Capture(CGDirectDisplayID display);
  void Pause();
  void Follow(CGDirectDisplayID display, int width, int height);
  void Restore(bool force);
  void Poll();
  bool Following() const;
  std::optional<CGRect> FrameFor(void* view, bool resizable);

 private:
  struct State;
  std::shared_ptr<State> state_;
};

}  // namespace crossdesk

#endif
