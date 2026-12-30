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

struct MacViewportConfig;

struct MacPrivacyOutput {
  CGDirectDisplayID id;
  bool built_in;
  bool was_asleep;
  CGPoint origin;
};

class MacPrivacyDisplayOff {
 public:
  ~MacPrivacyDisplayOff();
  bool Start(std::string& error, const MacViewportConfig& config);
  bool PollStart();
  bool Resize(const MacViewportConfig& config);
  bool Healthy() const;
  void Stop(bool wait = true);
  bool running() const { return socket_ >= 0; }
  bool recovered() const { return !running() && child_ < 0 && previous_displays_.empty(); }
  bool HasOriginalDisplay(CGDirectDisplayID id) const;
  CGDirectDisplayID target() const { return resizing_ ? 0 : target_; }

 private:
  bool resizing_ = false;
  int socket_ = -1;
  pid_t child_ = -1;
  CGDirectDisplayID target_ = 0;
  CGDirectDisplayID guard_target_ = 0;
  size_t target_bytes_ = 0;
  std::chrono::steady_clock::time_point start_deadline_{};
  std::chrono::steady_clock::time_point stop_deadline_{};
  std::chrono::steady_clock::time_point recovery_started_{};
  std::chrono::steady_clock::time_point next_restore_{};
  std::vector<MacPrivacyOutput> previous_displays_;
};

// Privacy and ordinary window matching may share one isolated desktop.
// Only the privacy backend owns the local input tap.
class MacDisplayLease {
 public:
  MacDisplayLease() = default;
  MacDisplayLease(const MacDisplayLease&) = delete;
  MacDisplayLease& operator=(const MacDisplayLease&) = delete;
  ~MacDisplayLease();
  bool Start(std::string& error, const MacViewportConfig* follow = nullptr);
  bool PollStart();
  bool Resize(const MacViewportConfig& config);
  bool Healthy() const;
  void Stop(bool wait = true);
  bool running() const { return acquired_; }
  bool recovered() const;
  CGDirectDisplayID target() const { return target_; }
  static bool PrivacyActive();
  static bool PreservesDisplay(CGDirectDisplayID id);
  static bool Supported();

 private:
  CGDirectDisplayID target_ = 0;
  bool acquired_ = false;
  bool follow_ = false;
};

int RunMacPrivacyDisplayGuard();

}  // namespace crossdesk

#endif
