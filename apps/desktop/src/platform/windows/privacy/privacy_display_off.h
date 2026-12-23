/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-03
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PRIVACY_DISPLAY_OFF_H_
#define _PRIVACY_DISPLAY_OFF_H_

#include <Windows.h>
#include <display_resolution.h>

#include "privacy_backend.h"

namespace crossdesk {

class WindowsPrivacyDisplayOff {
 public:
  ~WindowsPrivacyDisplayOff();
  // A follow request uses only the output guard, without the privacy
  // overlay, cursor changes, or input blocking.
  bool Start(std::string& error, DisplayResolution follow = {});
  PrivacyHealth Poll() const;
  void Stop(DWORD wait_ms = 100);
  bool active() const { return process_ != nullptr; }

 private:
  HANDLE process_ = nullptr;
  HANDLE stop_ = nullptr;
  HANDLE ready_ = nullptr;
  HANDLE restored_ = nullptr;
};

enum class PrivacyOutputState { inactive, transitioning, isolated };
PrivacyOutputState GetWindowsPrivacyOutputState();

// Delay restoration until the last reference releases the guard or it times out.
std::shared_ptr<void> HoldWindowsPrivacyDisplayRestore();
bool RenewWindowsPrivacyDisplayRestoreHold();

int RunWindowsPrivacyDisplayGuard(int argc, char** argv);

}  // namespace crossdesk

#endif
