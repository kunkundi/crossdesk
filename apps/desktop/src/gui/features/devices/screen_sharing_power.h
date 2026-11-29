/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-24
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SCREEN_SHARING_POWER_H_
#define _SCREEN_SHARING_POWER_H_

#include <memory>

namespace crossdesk {

// Wakes the display on the first admitted controller and holds idle-sleep
// inhibitors until the last one leaves. Call on the UI thread.
class ScreenSharingPower {
 public:
  ScreenSharingPower();
  ~ScreenSharingPower();
  ScreenSharingPower(const ScreenSharingPower&) = delete;
  ScreenSharingPower& operator=(const ScreenSharingPower&) = delete;

  void SetSharing(bool sharing);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  bool sharing_ = false;
};

}  // namespace crossdesk

#endif
