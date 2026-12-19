/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-14
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MOBILE_WINDOWS_UNLOCK_H_
#define _MOBILE_WINDOWS_UNLOCK_H_

#include <memory>
#include <string>
#include <string_view>

namespace crossdesk::mobile_controller {
class DeviceTrustIdentity;
class DirectConnection;

// One exchange per outgoing connection for Windows and, when enabled by the
// platform controller, macOS. Only verified, local events cross the platform
// bridge. Neither the account identifier nor plaintext goes into them.
class WindowsUnlock {
 public:
  struct Response {
    bool consumed = false;
    std::string reply;
    std::string event, target, platform;
    bool allow_blank = false;
  };
  WindowsUnlock();
  ~WindowsUnlock();
  void Start(bool enabled, const std::string& server, int port, const std::string& remote,
             bool macos_supported = false);
  static bool MayHandle(std::string_view data);
  Response Handle(std::string_view data, const DeviceTrustIdentity& trust,
                  const std::string& id, const std::string& name,
                  const DirectConnection& direct) noexcept;
  std::string Submit(const std::string& target, std::string_view password, bool blank) noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}  // namespace crossdesk::mobile_controller

#endif
