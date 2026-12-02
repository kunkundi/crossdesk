/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-29
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _D3D11_OPENGL_VIDEO_H_
#define _D3D11_OPENGL_VIDEO_H_

#include <memory>

#include "minirtc.h"

namespace crossdesk {

// Used only with the renderer's WGL context current. The returned texture is
// readable by GL until the next Convert or Reset, including on expose/redraw.
class D3D11OpenGlVideo {
 public:
  D3D11OpenGlVideo();
  ~D3D11OpenGlVideo();
  unsigned int Convert(const MiniRtcNativeVideoFrame& frame);
  void Reset();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace crossdesk

#endif
