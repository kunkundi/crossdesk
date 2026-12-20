/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-19
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOWS_INPUT_INJECTOR_H_
#define _WINDOWS_INPUT_INJECTOR_H_

#include <Windows.h>

#include <optional>

namespace crossdesk {

class DisplayInfo;

// Resolve the negotiated display against the current physical desktop bounds.
std::optional<RECT> GetWindowsInputDisplayBounds(const DisplayInfo& display);

enum class WindowsInputKind { keyboard, mouse };

// Opt in only on the remote input worker. UI/hook callers keep using the
// fallback worker. Desktop attachment is still checked for each injection.
class ScopedUserDesktopInputThread {
 public:
  ScopedUserDesktopInputThread() : previous_(current_) { current_ = this; }
  ~ScopedUserDesktopInputThread() { current_ = previous_; }
  ScopedUserDesktopInputThread(const ScopedUserDesktopInputThread&) = delete;
  ScopedUserDesktopInputThread& operator=(const ScopedUserDesktopInputThread&) =
      delete;
  static bool IsCurrent() { return current_ != nullptr; }
  static void SampleRoute(const char* reason, bool local, bool service_available,
                          WindowsInputKind kind, bool motion);
  void LogResult(const char* outcome) const;

 private:
  inline static thread_local ScopedUserDesktopInputThread* current_ = nullptr;
  ScopedUserDesktopInputThread* previous_;
  const char* reason_ = nullptr;
  const char* kind_ = nullptr;
  bool local_ = false;
  bool service_available_ = false;
};

bool HasHigherIntegrityForegroundWindow();
bool ShouldLogWindowsInputFailure();

// Buttons and wheels can target a background window. Moves still need to
// follow mouse capture when no physical target is supplied.
bool ShouldTryUserDesktopInput(bool consent, bool service_available,
                               WindowsInputKind kind = WindowsInputKind::keyboard,
                               const POINT* mouse_target = nullptr);

// Executes directly on an opted-in worker, or on the fallback input worker,
// attached to this process's current user input desktop. Returns a SendInput
// count and preserves the failure code in the calling thread's last-error value.
UINT SendInputOnUserDesktop(const INPUT& input);

// Synchronously injects one ordered batch. The caller owns the buffer until
// this function returns, including while the worker is using it.
UINT SendInputOnUserDesktop(INPUT* inputs, UINT count);

}  // namespace crossdesk

#endif
