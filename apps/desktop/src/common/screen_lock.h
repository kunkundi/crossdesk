/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-25
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SCREEN_LOCK_H_
#define _SCREEN_LOCK_H_

#ifdef _WIN32
#include <memory>
#endif

namespace crossdesk {

// Called on the application thread. True means the OS accepted the request,
// not that the asynchronous transition to the lock screen has finished.
bool LockScreen();
enum class ScreenLockState { unknown, unlocked, locked };
ScreenLockState QueryScreenLock();

#ifdef _WIN32
// System-wide monitor power commands can initiate sleep on Modern Standby.
bool CanRequestDisplaySleep();
// Request console display sleep and monitor the result on the UI thread.
void RequestDisplaySleep(std::shared_ptr<void> restore_hold = {});
#endif

}  // namespace crossdesk

#endif
