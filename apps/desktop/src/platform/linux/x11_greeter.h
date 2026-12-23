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

// A display number is not an identity. Bind each agent to a logind session.
// Only the host can explicitly bind again after discarding the old devices.
class X11Greeter {
 public:
  bool Wait();
  bool Active() const;
  const std::string& Session() const { return session_; }
  bool BindAgent(int socket, bool desktop, const std::string& session);
  bool WaitForDesktop(int channel, std::chrono::steady_clock::time_point deadline);
  void Revoke();
  bool CanWaitForDesktop() const;
  enum class Peer { ServiceManager, Greeter, Profile, Desktop };
  static bool AuthorizedPeer(int socket, Peer expected = Peer::Greeter);

 private:
  bool Bind(uid_t uid, bool desktop, const std::string& session);
  uid_t uid_ = 0;
  bool desktop_ = false;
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
