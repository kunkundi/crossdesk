/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-07
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CUDA_GRAPHICS_H_
#define _CUDA_GRAPHICS_H_

namespace crossdesk {

// Call before SDL or Slint initializes EGL/GLX. Only select PRIME automatically
// for a modesetting display paired with a single render-only NVIDIA GPU screen.
// Keep explicit driver selections and the system default on other desktops.
void ConfigureLinuxCudaGraphics();

}  // namespace crossdesk

#endif
