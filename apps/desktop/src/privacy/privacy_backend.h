/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-10
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PRIVACY_BACKEND_H_
#define _PRIVACY_BACKEND_H_

#include <atomic>
#include <memory>
#include <string>

namespace crossdesk {

struct PrivacyScreenText {
  std::string unlock_hint = "To turn off the privacy screen, press";
  std::string locked_hint = "Privacy screen is on. Local unlocking is disabled.";
  bool allow_local_unlock = true;
  bool black_screen = false;
  bool display_off = false;  // Selected when starting privacy; held until recovery.
};

struct PrivacyCapabilities {
  bool overlay = false;
  bool block_input = false;
  std::string reason;
  // A sleeping lock screen may need the isolated output before it can
  // produce its first frame. Activation still requires frame confirmation.
  bool prepare_before_capture = false;
};

struct PrivacyHealth {
  std::string failure;
  bool emergency_exit = false;
  bool ready = true;
  bool verification_pending = false;  // Report uncertainty while keeping an active cover.
  // Only for a continuously isolated output whose capture owner has already
  // confirmed a fresh frame and the requested desktop dimensions.
  bool reusing_captured_output = false;
};

// Lifecycle, message pumping and native resource operations run on the
// controller's message thread. Const metadata queries are serialized with
// those operations by the controller mutex and must not call native UI APIs.
// AppKit work is queued to the main thread without waiting under this mutex.
class PrivacyBackend {
 public:
  virtual ~PrivacyBackend() = default;
  virtual PrivacyCapabilities Query() = 0;
  virtual PrivacyCapabilities QueryForMode(bool display_off) { return Query(); }
  virtual bool Enable(bool block_input, const PrivacyScreenText& text,
                      std::string& error) = 0;
  // Update a live cover and its local shortcut policy without exposing the desktop.
  virtual void UpdateText(const PrivacyScreenText& text) {}
  virtual void Recover() = 0;
  virtual bool IsRecovered() const = 0;
  virtual bool RecoveryPending() const { return false; }
  virtual PrivacyHealth Poll() = 0;
  // Wait on both native window messages and controller commands.
  // Wake is the only backend operation callable from another thread.
  virtual void WaitForEvents(unsigned timeout_ms) = 0;
  virtual void Wake() = 0;
};

#ifdef _WIN32
// The privacy worker owns input protection. The capture thread owns the
// resizable desktop and decides whether the guard can be shared.
struct WindowsPrivacyDisplay {
  enum class State { idle, requested, shared, standalone, releasing };
  std::atomic<State> state{State::idle};
};
std::unique_ptr<PrivacyBackend> CreateWindowsPrivacyBackend(WindowsPrivacyDisplay* display = nullptr);
bool IsWindowsPrivacyDesktopAvailable(bool display_off = false, bool* locked = nullptr);
#endif
#ifdef __APPLE__
std::unique_ptr<PrivacyBackend> CreateMacPrivacyBackend();
// Flush queued AppKit cleanup after joining the controller at app shutdown.
void FlushMacPrivacyTasks();
#endif
#if defined(__linux__) && !defined(__OHOS__)
struct LinuxPrivacyDisplay;
std::unique_ptr<PrivacyBackend> CreateLinuxPrivacyBackend(LinuxPrivacyDisplay& display);
#endif

}  // namespace crossdesk

#endif  // _PRIVACY_BACKEND_H_
