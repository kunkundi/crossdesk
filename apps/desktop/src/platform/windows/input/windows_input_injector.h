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
struct DesktopInputResult;

// Resolve the negotiated display against the current physical desktop bounds.
std::optional<RECT> GetWindowsInputDisplayBounds(const DisplayInfo& display);

// Opt in only on the remote input worker. UI/hook callers keep using the
// fallback worker. Desktop attachment is still checked for each injection.
class ScopedUserDesktopInputThread {
 public:
  ScopedUserDesktopInputThread() { ++depth_; }
  ~ScopedUserDesktopInputThread() { --depth_; }
  ScopedUserDesktopInputThread(const ScopedUserDesktopInputThread&) = delete;
  ScopedUserDesktopInputThread& operator=(const ScopedUserDesktopInputThread&) =
      delete;
  static bool IsCurrent() { return depth_ != 0; }
 private:
  inline static thread_local unsigned depth_ = 0;
};

enum class WindowsInputKind { keyboard, mouse_move, mouse_button_or_wheel };

struct WindowsInputRoute {
  enum class Path { local, service, prefer_service };
  Path path;
  WindowsInputKind kind;
  bool service_available;
  const char* reason;

  bool UseLocal() const { return path == Path::local; }
  bool AllowsLocalFallback() const { return path != Path::service; }
  void LogResult(bool local, bool delivered) const;
};

DesktopInputResult LocalInputResult(UINT sent, size_t requested, DWORD error);
bool HasHigherIntegrityForegroundWindow();
// Returns true when the active foreground window should only receive input
// through the SYSTEM service path. This includes inaccessible system modal
// windows such as Windows hard-error dialogs.
bool RequiresWindowsInputService();
bool ShouldLogWindowsInputFailure();

// Buttons and wheels can target a background window. Moves still need to
// follow mouse capture when no physical target is supplied.
WindowsInputRoute SelectWindowsInputRoute(
    bool consent, bool service_available,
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
