/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _LINUX_UNLOCK_H_
#define _LINUX_UNLOCK_H_

#include <memory>
#include <string>
#include <string_view>

namespace crossdesk::linux_unlock {
struct LockedConsole {
  std::string session, username, account;
};
LockedConsole CurrentLock();
bool StillLocked(const LockedConsole& console);
enum class Outcome { pending, accepted, rejected, expired };
struct HostRequest;
std::shared_ptr<HostRequest> Request(const LockedConsole& console, std::string_view password);
Outcome Poll(const std::shared_ptr<HostRequest>& request);
}  // namespace crossdesk::linux_unlock

#endif
