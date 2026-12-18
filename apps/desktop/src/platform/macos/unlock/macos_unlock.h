/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-18
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MACOS_UNLOCK_H_
#define _MACOS_UNLOCK_H_

#include <sys/types.h>

#include <memory>
#include <string>
#include <string_view>

namespace crossdesk::macos_unlock {
struct LockedConsole {
  uid_t uid = 0;
  std::string user;
  std::string account;
};

bool CurrentLockAvailable();
LockedConsole CurrentLock();
bool StillLocked(const LockedConsole& expected);

enum class Outcome { pending, accepted, rejected, expired };
struct HostRequest;

std::shared_ptr<HostRequest> Request(const LockedConsole& expected, std::string_view password);
Outcome Poll(const std::shared_ptr<HostRequest>& request);
}  // namespace crossdesk::macos_unlock

#endif
