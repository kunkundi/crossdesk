/* Copyright (c) 2026 by DI JUNKUN, All Rights Reserved. */
#include "privacy_controller.h"
#include <chrono>
#include <cstring>
#include "rd_log.h"

namespace crossdesk {
namespace {
constexpr char kCaptureChanged[] = "Capture changed; privacy screen is being turned off";
constexpr char kVerificationPending[] = "Privacy screen verification is pending; keeping the cover active";
}
uint64_t PrivacyController::Now() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}
PrivacyController::PrivacyController(Factory factory) {
  status_.state = PrivacyState::unsupported;
  std::strcpy(status_.reason, "Privacy screen is not available on this platform");
#ifdef _WIN32
  if (!factory) factory = CreateWindowsPrivacyBackend;
#elif defined(__APPLE__)
  if (!factory) factory = CreateMacPrivacyBackend;
#elif (defined(__linux__) && !defined(__OHOS__))
  if (!factory) factory = CreateLinuxPrivacyBackend;
#endif
  thread_ = std::thread([this, factory] { Run(factory); });
}
PrivacyController::~PrivacyController() { Shutdown(); }
void PrivacyController::WakeLocked() {
  if (backend_) backend_->Wake();
  wake_.notify_all();
}
void PrivacyController::Shutdown() {
  {
    std::lock_guard lock(mutex_);
    quit_ = true;
    WakeLocked();
  }
  if (thread_.joinable()) thread_.join();
#ifdef __APPLE__
  FlushMacPrivacyTasks();
#endif
}
PrivacyStatus PrivacyController::Snapshot() const {
  std::lock_guard lock(mutex_);
  auto status = status_;
#ifdef _WIN32
  // A settings change takes effect on the next activation. Report the
  // current cover's capability while it is still in use.
  status.lock_screen_supported = status.supported &&
      (status.overlay_active ? preparing_display_off_ : text_.display_off);
#endif
  return status;
}
bool PrivacyController::Requested() const {
  std::lock_guard lock(mutex_);
  return engaged_.load() || (automatic_enable_ && resume_after_unlock_);
}
bool PrivacyController::PreparingDisplayOff() const {
  if (!engaged_.load()) return false;
  std::lock_guard lock(mutex_);
  return status_.state == PrivacyState::starting &&
         (enable_pending_ ? text_.display_off : preparing_display_off_);
}
void PrivacyController::SetText(const PrivacyScreenText& text) {
  std::lock_guard lock(mutex_);
  if (text_.unlock_hint == text.unlock_hint && text_.locked_hint == text.locked_hint &&
      text_.allow_local_unlock == text.allow_local_unlock &&
      text_.black_screen == text.black_screen && text_.picture == text.picture &&
      text_.picture_path == text.picture_path &&
      text_.display_off == text.display_off) return;
  if (text_.display_off != text.display_off && !engaged_.load()) last_capability_check_ = 0;
  text_ = text;
  text_pending_ = true;
  WakeLocked();
}
void PrivacyController::SetState(PrivacyState state, const std::string& reason) {
  status_.state = state;
  status_.physical_displays_off = state == PrivacyState::on && preparing_display_off_;
  status_.remote_paused = false; // Wire compatibility; privacy never pauses a session.
  ++status_.revision;
  std::strncpy(status_.reason, reason.c_str(), sizeof(status_.reason) - 1);
  status_.reason[sizeof(status_.reason) - 1] = '\0';
  LOG_INFO("Privacy: state={}, overlay={}, input_blocked={}, reason={}",
           static_cast<int>(state), status_.overlay_active, status_.input_blocked, reason);
}
void PrivacyController::RejectCommand(const std::string& reason) {
  std::lock_guard lock(mutex_);
  if (disable_pending_) {
    failure_ = reason;
    SetState(PrivacyState::failed, reason);
  } else if (engaged_.load()) {
    // A rejected command must not remove an already working cover.
    SetState(status_.state, reason);
  } else {
    SetState(PrivacyState::failed, reason);
  }
}
void PrivacyController::Enable(bool block_input, bool wait_for_recovery) {
  std::lock_guard lock(mutex_);
  if (quit_) return;
  if (engaged_.load() && !disable_pending_) {
    // Another controller may have restored privacy before this lock arrived.
    // Acknowledge it so this controller does not wait for a nonexistent transition.
    if (wait_for_recovery) SetState(status_.state, status_.reason);
    return;
  }
  if (disable_pending_ && !wait_for_recovery) return;
  if (!status_.supported || (block_input && !status_.input_block_supported)) {
    SetState(PrivacyState::unsupported, "Privacy screen is unavailable");
    return;
  }
  engaged_.store(true);
  block_requested_ = block_input;
  automatic_enable_ = false;
  resume_after_unlock_ = false;
  enable_pending_ = true;
  failure_.clear();
  started_ = Now();
  SetState(PrivacyState::starting, "Enabling privacy screen");
  WakeLocked();
}
void PrivacyController::EnableOnConnection() {
  std::lock_guard lock(mutex_);
  EnableOnConnectionLocked();
}
void PrivacyController::EnableOnConnectionLocked() {
  if (quit_ || (engaged_.load() && !disable_pending_)) return;
  // A reconnect may arrive before asynchronous AppKit recovery has completed.
  engaged_.store(true);
  block_requested_ = true;
  automatic_enable_ = true;
  resume_after_unlock_ = false;
  enable_pending_ = true;
  failure_.clear();
  started_ = Now();
  SetState(PrivacyState::starting, "Enabling privacy on connection");
  WakeLocked();
}
void PrivacyController::Disable() {
  std::lock_guard lock(mutex_);
  DisableLocked();
}
void PrivacyController::DisableLocked() {
  // A suspended session is no longer engaged, but still has automatic intent.
  automatic_enable_ = false;
  resume_after_unlock_ = false;
  // Nothing to restore when privacy is already off and no cleanup is retrying.
  if (quit_ || (!engaged_.load() && !disable_pending_)) return;
  enable_pending_ = false;
  failure_.clear();
  disable_pending_ = true;
  SetState(PrivacyState::stopping, "Restoring local desktop and input");
  WakeLocked();
}
void PrivacyController::Disconnected() { Disable(); }
void PrivacyController::SuspendForDesktop() {
  std::lock_guard lock(mutex_);
  if (quit_) return;
  if (automatic_enable_) resume_after_unlock_ = true;
#ifdef _WIN32
  // A virtual display can stay isolated across a console lock. The Windows
  // backend checks session ownership and rejects other secure desktops in
  // QueryForMode and Poll, including while input callbacks are in flight.
  if (enable_pending_ ? text_.display_off : preparing_display_off_) return;
#endif
  FailLocked(automatic_enable_
                 ? "Secure desktop or lock screen; automatic privacy will resume after desktop recovery"
                 : "Secure desktop or lock screen; privacy screen will turn off");
}
void PrivacyController::ResumeAfterDesktopRecovery() {
  std::lock_guard lock(mutex_);
  // Wait for the entire post-unlock restart, including display selection.
  // Other capture-running notifications can arrive earlier during recovery.
  if (capture_running_ && resume_after_unlock_ && automatic_enable_) {
    resume_after_unlock_ = false;
    EnableOnConnectionLocked();
  }
}
void PrivacyController::CancelAutomaticResume() {
  std::lock_guard lock(mutex_);
  resume_after_unlock_ = false;
  // Changing the setting cancels pending activation, but leaves an already
  // active cover under the explicit on/off controls.
  if (automatic_enable_ && enable_pending_) DisableLocked();
  automatic_enable_ = false;
}
void PrivacyController::FailLocked(const std::string& reason) {
  if (!engaged_.load() || disable_pending_) return;
  failure_ = reason;
  enable_pending_ = false;
  disable_pending_ = true;
  SetState(PrivacyState::failed, reason);
  WakeLocked();
}
void PrivacyController::Fail(const std::string& reason) {
  std::lock_guard lock(mutex_);
  FailLocked(reason);
}
void PrivacyController::NoteHostDisplayOffFrame(uint64_t tick) {
  auto previous = DisplayOffFrameTime();
  while (tick > previous && !display_off_frame_.compare_exchange_weak(previous, tick)) {}
}
void PrivacyController::CaptureDisplayLost() {
  std::lock_guard lock(mutex_);
  capture_running_ = false;
  WakeLocked();
}
void PrivacyController::CaptureChanged(bool running) {
  std::lock_guard lock(mutex_);
  // Windows announces a stopped capture while preparing the first session.
  // Keep automatic privacy pending until capture starts, within its deadline.
  // Once capture was running or backend enable began, a stop remains a fault.
  const bool waiting_for_initial_capture =
      automatic_enable_ && enable_pending_ && !capture_running_;
  capture_running_ = running;
  if (!running && !waiting_for_initial_capture &&
      !(preparing_display_off_ && status_.state == PrivacyState::starting))
    FailLocked(kCaptureChanged);
  WakeLocked();
}
void PrivacyController::IdleCaptureStopped() {
  std::lock_guard lock(mutex_);
  // Stop() runs without the admission lock. Its final capture notification
  // may have interrupted the next controller's automatic activation.
  if (automatic_enable_ && !resume_after_unlock_ && !capture_running_ &&
      failure_ == kCaptureChanged)
    EnableOnConnectionLocked();
}
void PrivacyController::Run(Factory factory) {
  // Only this thread touches backend_; Wake() is safe to call concurrently.
  // Native enable/teardown can block for seconds, so those calls run with the
  // mutex released to keep Snapshot()/Enable()/Disable() responsive.
  std::unique_lock lock(mutex_);
  try {
    lock.unlock();
    auto backend = factory ? factory() : nullptr;
    lock.lock();
    backend_ = std::move(backend);
    // Windows shell queries and message dispatch can wait on the GUI thread.
    const auto query = [&] {
      const bool display_off = text_.display_off;
      lock.unlock();
      auto caps = backend_ ? backend_->QueryForMode(display_off) : PrivacyCapabilities{};
      lock.lock();
      return caps;
    };
    bool display_off = false;
    bool black_screen = false;
    bool picture = false;
    std::string picture_path;
    uint64_t isolated_since = 0;
    uint64_t activation_tick = 0;
    while (!quit_) {
      if (last_capability_check_ == 0 ||
          (!engaged_.load() && Now() - last_capability_check_ >= 2000)) {
        last_capability_check_ = Now();
        const auto caps = query();
        if (quit_) break;
        const bool changed = status_.supported != caps.overlay ||
                             status_.input_block_supported != caps.block_input;
        status_.supported = caps.overlay;
        status_.input_block_supported = caps.block_input;
        // Cleanup can finish and capture can recover without either capability
        // changing. Publish off so controllers can retry the failed request.
        const bool retry_ready = status_.state == PrivacyState::failed &&
                                 capture_running_ && caps.overlay &&
                                 (!block_requested_ || caps.block_input);
        if (!engaged_.load() &&
            (changed || status_.revision == 0 || retry_ready)) {
          SetState(caps.overlay ? PrivacyState::off : PrivacyState::unsupported,
                   caps.reason);
        }
      }
      if (disable_pending_) {
        if (backend_) {
          lock.unlock();
          backend_->Recover();
          lock.lock();
        }
        if (backend_ && backend_->RecoveryPending()) {
          lock.unlock();
          backend_->WaitForEvents(25);
          lock.lock();
          continue;
        }
        preparing_display_off_ = false;
        disable_pending_ = false;
        if (backend_ && !backend_->IsRecovered()) {
          enable_pending_ = false;
          disable_pending_ = true; // Retry native cleanup without affecting the session.
          // Report the stuck cleanup once; every retry would otherwise bump
          // the revision and rebroadcast the status to all controllers.
          if (status_.state != PrivacyState::failed)
            SetState(PrivacyState::failed, "Could not release every privacy resource");
        } else {
          status_.overlay_active = status_.input_blocked = false;
          if (!enable_pending_) {
            engaged_.store(false);
            SetState(failure_.empty() ? PrivacyState::off : PrivacyState::failed,
                     failure_.empty() ? "Privacy screen is off" : failure_);
          }
        }
      }
      if (enable_pending_ && !disable_pending_) {
        const auto caps = query();
        if (quit_) break;
        if (!enable_pending_ || disable_pending_) continue;
        status_.supported = caps.overlay;
        status_.input_block_supported = caps.block_input;
        if (!caps.overlay || (block_requested_ && !caps.block_input)) {
          FailLocked("Privacy screen unavailable: " + caps.reason);
        } else if (!capture_running_ && !caps.prepare_before_capture) {
          if (!automatic_enable_ || Now() - started_ > 10000)
            FailLocked("No desktop capture available for privacy screen");
        } else {
          enable_pending_ = false;
          const bool block_input = block_requested_;
          const PrivacyScreenText text = text_;
          display_off = text.display_off;
          black_screen = text.black_screen;
          picture = text.picture;
          picture_path = text.picture_path;
          preparing_display_off_ = display_off;
          activation_tick = Now();
          isolated_since = 0;
          std::string error;
          lock.unlock();
          const bool enabled = backend_->Enable(block_input, text, error);
          lock.lock();
          if (!enabled) {
            // No-op if a disable arrived meanwhile; that path recovers anyway.
            FailLocked(error);
          } else {
            status_.overlay_active = true;
            status_.input_blocked = block_input;
            started_ = Now();
          }
        }
      }
      if (text_pending_ && backend_) {
        auto text = text_;
        // Switching physical outputs or a different cover style takes effect
        // on the next activation. A replacement picture and live unlock or
        // language edits are forwarded to the current cover.
        if (status_.overlay_active &&
            (text.display_off != display_off || text.picture != picture)) {
          text.display_off = display_off;
          text.black_screen = black_screen;
          text.picture = picture;
          text.picture_path = picture_path;
        } else {
          black_screen = text.black_screen;
          picture = text.picture;
          picture_path = text.picture_path;
        }
        text_pending_ = false;
        lock.unlock();
        backend_->UpdateText(text);
        lock.lock();
      }
      const bool monitoring = engaged_.load() && !disable_pending_;
      lock.unlock();
      const auto health = backend_ ? backend_->Poll() : PrivacyHealth{};
      lock.lock();
      if (quit_) break;
      if (monitoring && engaged_.load() && !disable_pending_) {
        if (health.emergency_exit && text_.allow_local_unlock) {
          ++status_.local_unlock_revision;
          automatic_enable_ = false;
          resume_after_unlock_ = false;
          failure_.clear();
          enable_pending_ = false;
          disable_pending_ = true;
          SetState(PrivacyState::stopping, "Local shortcut: restoring desktop and input");
        } else if (!health.failure.empty()) {
          FailLocked(health.failure);
        } else if (status_.state == PrivacyState::on) {
          const bool pending = std::strcmp(status_.reason, kVerificationPending) == 0;
          if (health.verification_pending != pending)
            SetState(PrivacyState::on,
                     health.verification_pending ? kVerificationPending : "Privacy screen is on");
        } else if (!enable_pending_ && status_.state == PrivacyState::starting) {
          if (display_off && health.ready && !isolated_since) isolated_since = Now();
          if (health.ready && (!display_off || DisplayOffFrameTime() > activation_tick)) {
            if (display_off)
              LOG_INFO("Privacy: isolated desktop frame confirmed");
            SetState(PrivacyState::on, "Privacy screen is on");
          } else if (isolated_since && Now() - isolated_since > 10000)
            FailLocked("No captured frame from the isolated desktop");
          else if (Now() - started_ > (display_off ? 150000u : 3000u))
            FailLocked("Privacy screen did not become ready");
        }
      }
      if (backend_) {
        const unsigned timeout = engaged_.load() || disable_pending_ ? 25 : 2000;
        lock.unlock();
        backend_->WaitForEvents(timeout);
        lock.lock();
      } else {
        wake_.wait(lock, [this] { return quit_ || enable_pending_ || disable_pending_; });
      }
    }
  } catch (const std::exception& e) {
    if (!lock.owns_lock()) lock.lock();
    // The worker is gone: nothing can resolve a later Enable(), so report the
    // fault and stop accepting requests instead of parking them in "starting".
    status_.supported = status_.input_block_supported = false;
    status_.overlay_active = status_.input_blocked = false;
    engaged_.store(false);
    quit_ = true;
    SetState(PrivacyState::failed, std::string("Privacy component failed: ") + e.what());
  }
  if (backend_) {
    lock.unlock();
    backend_->Recover();
    lock.lock();
    auto retired = std::move(backend_);
    lock.unlock();  // Native window destruction may dispatch messages, too.
  }
}
}  // namespace crossdesk
