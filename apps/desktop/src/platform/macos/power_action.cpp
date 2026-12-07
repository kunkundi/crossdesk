/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "power_action.h"

namespace crossdesk {

// macOS 关机需要 root 或 System Events 授权确认，桌面进程无法在无人值守时执行。
bool HostPowerActionAvailable() { return false; }

bool RequestHostPowerAction(PowerAction, std::string* reason) {
  if (reason) *reason = "unsupported";
  return false;
}

}  // namespace crossdesk
