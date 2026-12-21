/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-21
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MOBILE_WAKE_H_
#define _MOBILE_WAKE_H_

#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <string_view>

namespace crossdesk::mobile_controller {
class DeviceTrustIdentity;

class MobileWake {
 public:
  using Send = std::function<bool(const std::string&)>;
  // Execute on the serialized RTC queue. Only foreground dialogs poll.
  std::string Run(std::string_view command, const std::string& self,
                  const DeviceTrustIdentity* identity, const Send& send);
  void Receive(std::string_view packet);
  static std::string Offer(std::string_view packet);

 private:
  using Clock = std::chrono::steady_clock;
  std::mutex mutex_;
  std::string request_, response_;
  std::string target_, host_, controller_;
  int64_t token_ = 0;
  unsigned port_ = 0;
  bool sending_ = false;
  Clock::time_point started_{}, next_probe_{};
  std::future<bool> job_;
};
}  // namespace crossdesk::mobile_controller

#endif
