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
  // The capture owner starts one resizable output. Privacy claims that
  // guard, including when the capture owner runs in the host service.
  bool StartPrivacy(std::string& error, bool require_shared = false);
  bool Start(std::string& error, DisplayResolution follow, bool allow_setup,
             const std::vector<DisplayResolution>& viewport_modes = {});
  // Shared replacements must use the guard's isolated secondary output.
  bool Replace(DisplayResolution follow, const std::vector<DisplayResolution>& viewport_modes,
               bool shared);
  // Retain the extension independently of the primary desktop lease.
  std::shared_ptr<void> Extend(DisplayResolution size = {}, std::shared_ptr<void>* handoff = nullptr);
  void ConfirmFollowCapture();
  PrivacyHealth Poll();
  void Stop(DWORD wait_ms = 100);
  bool active() const { return process_ || borrowed_; }

 private:
  HANDLE process_ = nullptr;
  HANDLE stop_ = nullptr;
  HANDLE ready_ = nullptr;
  HANDLE restored_ = nullptr;
  HANDLE matched_ = nullptr;
  HANDLE updates_ = nullptr;
  HANDLE borrowed_ = nullptr;
  bool borrowed_ready_ = false;
  ULONGLONG borrow_deadline_ = 0;
};

enum class PrivacyOutputState { inactive, transitioning, isolated };
PrivacyOutputState GetWindowsPrivacyOutputState();
bool WindowsPrivacyUsesVirtualFollow();

// Delay restoration until the last reference releases the guard or it times out.
std::shared_ptr<void> HoldWindowsPrivacyDisplayRestore();
bool RenewWindowsPrivacyDisplayRestoreHold();

int RunWindowsPrivacyDisplayGuard(int argc, char** argv);

}  // namespace crossdesk

#endif
