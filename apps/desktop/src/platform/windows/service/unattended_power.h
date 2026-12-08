/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-08
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _UNATTENDED_POWER_H_
#define _UNATTENDED_POWER_H_

#include <Windows.h>
#include <powrprof.h>

#include <mutex>
#include <string>

#include "rd_log.h"

namespace crossdesk {

// Subscribe in the interactive host: Modern Standby can suspend this process
// while the service in session zero still gets time to run its watchdog.
class UnattendedPower {
 public:
  explicit UnattendedPower(const std::wstring& stop_event_name) {
    // Either event can be absent when an older service launches a newer host.
    heartbeat_ = OpenEventW(EVENT_MODIFY_STATE, FALSE,
                            (stop_event_name + L".heartbeat").c_str());
    suspended_ = OpenEventW(EVENT_MODIFY_STATE, FALSE,
                            (stop_event_name + L".suspended").c_str());
    const DWORD error = PowerRegisterSuspendResumeNotification(
        DEVICE_NOTIFY_CALLBACK, &subscription_, &registration_);
    if (error != ERROR_SUCCESS) {
      registration_ = nullptr;
      LOG_WARN("Cannot subscribe to unattended host power events: error={}", error);
    }
  }

  ~UnattendedPower() {
    if (registration_) PowerUnregisterSuspendResumeNotification(registration_);
    if (suspended_) CloseHandle(suspended_);
    if (heartbeat_) CloseHandle(heartbeat_);
  }

  void SignalHeartbeat() const {
    if (heartbeat_) SetEvent(heartbeat_);
  }

  bool ConsumeResume() {
    std::lock_guard lock(mutex_);
    if (state_ != State::resumed) return false;
    state_ = State::running;
    return true;
  }

 private:
  enum class State { running, suspended, resumed };

  static ULONG CALLBACK OnPowerEvent(void* context, ULONG type, void*) {
    auto& host = *static_cast<UnattendedPower*>(context);
    std::lock_guard lock(host.mutex_);
    if (type == PBT_APMSUSPEND) {
      if (host.suspended_) SetEvent(host.suspended_);
      host.state_ = State::suspended;
    } else if (type == PBT_APMRESUMEAUTOMATIC ||
               (type == PBT_APMRESUMESUSPEND && host.state_ == State::suspended)) {
      if (host.state_ == State::suspended) {
        // Give the main loop one normal watchdog window, even if the monitor
        // did not run between suspend and resume. Duplicate wakes add no time.
        host.SignalHeartbeat();
        if (host.suspended_) ResetEvent(host.suspended_);
      }
      // An automatic wake can arrive without an observed suspend. Probe the
      // transport then too; the follow-up user-activity wake needs no probe.
      host.state_ = State::resumed;
    }
    return ERROR_SUCCESS;
  }

  HANDLE heartbeat_ = nullptr;
  HANDLE suspended_ = nullptr;
  std::mutex mutex_;
  State state_ = State::running;
  DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS subscription_{OnPowerEvent, this};
  HPOWERNOTIFY registration_ = nullptr;
};

}  // namespace crossdesk

#endif
