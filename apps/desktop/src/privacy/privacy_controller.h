/* Copyright (c) 2026 by DI JUNKUN, All Rights Reserved. */
#ifndef _PRIVACY_CONTROLLER_H_
#define _PRIVACY_CONTROLLER_H_

#include <remote_action.h>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include "privacy_backend.h"
#if defined(__linux__) && !defined(__OHOS__)
#include "../platform/linux/privacy/privacy_display_off.h"
#endif

namespace crossdesk {

// Display-off activation requires live capture, even while publication of
// desktop frames is deferred. Backend failure releases the optional privacy mode.
class PrivacyController {
 public:
  using Factory = std::function<std::unique_ptr<PrivacyBackend>()>;
  explicit PrivacyController(Factory factory = {});
  ~PrivacyController();
  PrivacyController(const PrivacyController&) = delete;
  PrivacyController& operator=(const PrivacyController&) = delete;
  PrivacyStatus Snapshot() const;
  void SetText(const PrivacyScreenText& text);
  void Enable(bool block_input, bool wait_for_recovery = false);
  void RejectCommand(const std::string& reason);
  void EnableOnConnection();
  // Preserve automatic session intent while Windows shows another desktop.
  void SuspendForDesktop();
  void ResumeAfterDesktopRecovery();
  void CancelAutomaticResume();
  void Disable();
  void Disconnected();
  void Shutdown();
  void Fail(const std::string& reason);
  bool Engaged() const { return engaged_.load(); }
  // Includes automatic privacy suspended until the user desktop recovers.
  bool Requested() const;
  bool PreparingDisplayOff() const;
  void CaptureChanged(bool running);
  void NoteDisplayOffFrame() { display_off_frame_.store(Now(), std::memory_order_relaxed); }
  uint64_t DisplayOffFrameTime() const { return display_off_frame_.load(std::memory_order_relaxed); }
  void NoteHostDisplayOffFrame(uint64_t tick);
  void IdleCaptureStopped();
  // A recoverable source change leaves the local privacy covers in place.
  void CaptureDisplayLost();
#if defined(__linux__) && !defined(__OHOS__)
  LinuxPrivacyDisplay& LinuxDisplay() { return linux_display_; }
#endif

 private:
  void Run(Factory factory);
  void WakeLocked();
  void SetState(PrivacyState state, const std::string& reason);
  void FailLocked(const std::string& reason);
  void EnableOnConnectionLocked();
  void DisableLocked();
  static uint64_t Now();
  mutable std::mutex mutex_;
  std::condition_variable wake_;
  std::thread thread_;
#if defined(__linux__) && !defined(__OHOS__)
  LinuxPrivacyDisplay linux_display_;
#endif
  std::unique_ptr<PrivacyBackend> backend_;
  PrivacyStatus status_{};
  PrivacyScreenText text_;
  bool text_pending_ = false;
  std::atomic<bool> engaged_{false};
  bool quit_ = false;
  bool enable_pending_ = false;
  bool disable_pending_ = false;
  bool block_requested_ = false;
  bool automatic_enable_ = false;
  bool resume_after_unlock_ = false;
  bool capture_running_ = false;
  bool preparing_display_off_ = false;
  std::atomic<uint64_t> display_off_frame_{0};
  std::string failure_;
  uint64_t started_ = 0;
  uint64_t last_capability_check_ = 0;
};
}  // namespace crossdesk
#endif
