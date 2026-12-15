/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-25
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "screen_lock.h"
#include "service/interactive_desktop.h"

#include <windows.h>

#include "rd_log.h"

namespace crossdesk {

ScreenLockState QueryScreenLock() {
  DWORD flags;
  if (!QueryActiveSessionFlags(flags)) return ScreenLockState::unknown;
  if (flags == WTS_SESSIONSTATE_LOCK) return ScreenLockState::locked;
  if (flags == WTS_SESSIONSTATE_UNLOCK) return ScreenLockState::unlocked;
  return ScreenLockState::unknown;
}

bool LockScreen() {
  if (LockWorkStation()) return true;
  LOG_WARN("LockWorkStation failed: {}", GetLastError());
  return false;
}

}  // namespace crossdesk
