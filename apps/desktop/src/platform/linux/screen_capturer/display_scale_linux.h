/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-25
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_SCALE_LINUX_H_
#define _DISPLAY_SCALE_LINUX_H_

#include <functional>
#include <string>
#include <vector>

#include <display_resolution.h>
#include "display_info.h"

namespace crossdesk {

// The setter receives a requested percentage. The restorer receives the
// last applied one, so it can leave subsequent local changes untouched.
struct LinuxScaleControl {
  std::string target;
  std::function<bool(int)> apply;
  std::function<bool(int)> restore;
};

class LinuxScaleOverride {
 public:
  bool Apply(LinuxScaleControl control, int current, int percent);
  bool Restore();
  bool Empty() const { return !applied_; }

 private:
  LinuxScaleControl original_;
  int applied_ = 0;
};

LinuxScaleControl QueryLinuxDisplayScale(const std::vector<DisplayInfo>& displays,
    std::vector<DisplayResolutionInfo>& modes, uint32_t evdi_output);
LinuxScaleControl QueryMutterScale(const std::string& output, DisplayResolutionInfo& info,
                                   uint32_t wayland_stream);

}  // namespace crossdesk

#endif
