/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-03
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PRIVACY_DISPLAY_OFF_H_
#define _PRIVACY_DISPLAY_OFF_H_

#include <CoreGraphics/CoreGraphics.h>
#include <sys/types.h>

#include <string>
#include <vector>

namespace crossdesk {

class MacPrivacyDisplayOff {
 public:
  ~MacPrivacyDisplayOff();
  bool Start(std::string& error);
  bool Healthy() const;
  void Stop();
  CGDirectDisplayID target() const { return target_; }

 private:
  int socket_ = -1;
  pid_t child_ = -1;
  CGDirectDisplayID target_ = 0;
  std::vector<CGDirectDisplayID> previous_displays_;
};

int RunMacPrivacyDisplayGuard();

}  // namespace crossdesk

#endif
