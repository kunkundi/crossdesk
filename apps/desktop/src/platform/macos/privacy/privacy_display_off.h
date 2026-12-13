/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-03
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PRIVACY_DISPLAY_OFF_H_
#define _PRIVACY_DISPLAY_OFF_H_

#include <CoreGraphics/CoreGraphics.h>
#include <sys/types.h>

#include <chrono>
#include <string>
#include <vector>

namespace crossdesk {

struct MacPrivacyOutput {
  CGDirectDisplayID id;
  bool built_in;
  bool was_asleep;
};

class MacPrivacyDisplayOff {
 public:
  ~MacPrivacyDisplayOff();
  bool Start(std::string& error);
  bool PollStart();
  bool Healthy() const;
  void Stop();
  bool running() const { return socket_ >= 0; }
  bool recovered() const { return !running() && previous_displays_.empty(); }
  CGDirectDisplayID target() const { return target_; }

 private:
  int socket_ = -1;
  pid_t child_ = -1;
  CGDirectDisplayID target_ = 0;
  CGDirectDisplayID guard_target_ = 0;
  size_t target_bytes_ = 0;
  std::chrono::steady_clock::time_point start_deadline_{};
  std::chrono::steady_clock::time_point recovery_started_{};
  std::chrono::steady_clock::time_point next_restore_{};
  std::vector<MacPrivacyOutput> previous_displays_;
};

int RunMacPrivacyDisplayGuard();

}  // namespace crossdesk

#endif
