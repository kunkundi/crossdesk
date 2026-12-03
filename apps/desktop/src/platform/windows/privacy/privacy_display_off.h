/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-03
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PRIVACY_DISPLAY_OFF_H_
#define _PRIVACY_DISPLAY_OFF_H_

#include <Windows.h>
#include <functional>
#include <optional>
#include <string>

#include "privacy_backend.h"

namespace crossdesk {

class WindowsPrivacyDisplayOff {
 public:
  ~WindowsPrivacyDisplayOff();
  bool Start(std::string& error, DisplayResolution target);
  PrivacyHealth Poll() const;
  void Stop();
  bool active() const { return process_ != nullptr; }

 private:
  HANDLE process_ = nullptr;
  HANDLE stop_ = nullptr;
  HANDLE ready_ = nullptr;
};

enum class PrivacyOutputState { inactive, transitioning, isolated };
PrivacyOutputState GetWindowsPrivacyOutputState();

// Runs only while the guard owns this isolated output. Teardown waits for an
// in-flight change before unplugging the virtual monitor or restoring the desktop.
// nullopt identifies an ordinary or borrowed display. A failed/contended
// guarded operation returns false and must not fall back to an unguarded write.
std::optional<bool> WithOwnedPrivacyDisplay(const std::wstring& device, const std::function<bool()>& apply = {});

int RunWindowsPrivacyDisplayGuard(int argc, char** argv);

}  // namespace crossdesk

#endif
