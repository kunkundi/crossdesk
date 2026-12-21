/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-07
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CUDA_GRAPHICS_H_
#define _CUDA_GRAPHICS_H_

namespace crossdesk {

// Snapshot the effective startup settings before Slint creates its first window.
// Never initialize CUDA or override the desktop's GPU selection here.
void LogLinuxGraphicsStartup(const char* sdl_driver, bool xwayland);

}  // namespace crossdesk

#endif
