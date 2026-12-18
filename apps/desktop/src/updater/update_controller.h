/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _UPDATE_CONTROLLER_H_
#define _UPDATE_CONTROLLER_H_

#include "updater/update_core.h"
#include <chrono>
#include <future>
#include <optional>

namespace crossdesk::updater {
class Controller {
 public:
  // Only Windows can initiate installation without an explicit user request.
#ifdef _WIN32
  static constexpr bool kSupportsIdleInstall = true;
#else
  static constexpr bool kSupportsIdleInstall = false;
#endif
  enum class State { Idle, Downloading, WaitingToRetry, Downloaded, Preparing, Ready, Failed };
  struct AutomaticUpdate {
    bool download;
    bool install;
    bool idle;
    bool confirming = false;
  };
  using Clock = std::chrono::steady_clock;
  explicit Controller(fs::path cache);
  ~Controller();
  bool Supported() const;
  bool Available(const std::string& envelope, const std::string& version) const;
  void Start(const std::string& envelope, HttpProxyRoute proxy = {});
  // Call before Poll, including while downloading or awaiting authorization.
  // A null candidate withdraws permission for an automatic job only.
  bool ScheduleAutomatic(const std::string* envelope, AutomaticUpdate options,
                         const std::function<HttpProxyRoute()>& proxy,
                         Clock::time_point now = Clock::now());
  void Defer(const std::string& envelope);
  bool installing_when_idle() const { return action_ == Action::IdleInstall && busy(); }
  bool downloading_in_background() const { return action_ == Action::Download && busy(); }
  // Returns true only after a live helper has acknowledged the prepared job.
  bool Poll(bool allow_commit = true, Clock::time_point now = Clock::now());
  void Cancel();
  void ConfirmStartup();
  State state() const { return state_; }
  bool verifying() const { return busy() && verifying_.load(); }
  std::chrono::seconds retry_remaining(Clock::time_point now = Clock::now()) const {
    if (state_ != State::WaitingToRetry || now >= deadline_) return {};
    return std::chrono::ceil<std::chrono::seconds>(deadline_ - now);
  }
  int progress() const { return progress_.load(); }
  const std::string& error() const { return error_; }
  bool busy() const { return state_ == State::Downloading || state_ == State::Preparing; }
 private:
  enum class Action { Download, IdleInstall, ManualInstall };
  void Begin(Action action, const std::string& envelope, HttpProxyRoute proxy);
  fs::path cache_, job_;
  State state_ = State::Idle;
  Action action_ = Action::ManualInstall;
  std::string error_;
  mutable std::string checked_envelope_;
  mutable std::string verified_version_;
  std::string candidate_, deferred_envelope_;
  std::optional<Clock::time_point> idle_since_;
  std::atomic<int> progress_{0};
  std::atomic<bool> verifying_{false};
  std::atomic<bool> cancel_{false};
  std::future<fs::path> pending_;
  std::size_t retry_step_ = 0;
  Clock::time_point deadline_{};  // Next download attempt or helper readiness timeout.
};
}  // namespace crossdesk::updater

#endif
