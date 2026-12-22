/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _X11_GREETER_H_
#define _X11_GREETER_H_

#include <systemd/sd-login.h>

#include <chrono>
#include <memory>
#include <mutex>
#include <string>

namespace crossdesk {

// One process serves exactly one greeter. The display number alone is not
// an identity: LightDM can reuse the X server for the next login.
class X11Greeter {
 public:
  bool Wait();
  bool Active() const;
  const std::string& Session() const { return session_; }
  static bool AuthorizedPeer(int socket, const std::string& session = {});

 private:
  std::string session_;
  std::string display_;
  std::unique_ptr<sd_login_monitor, decltype(&sd_login_monitor_unref)> monitor_{
      nullptr, sd_login_monitor_unref};
  mutable std::mutex mutex_;
  mutable std::chrono::steady_clock::time_point recheck_{};
  mutable bool revoked_ = false;
};

}  // namespace crossdesk

#endif
