/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-23
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _X11_SESSION_H_
#define _X11_SESSION_H_

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace crossdesk {

class KeyboardCapturer;
class MouseController;
class ScreenCapturer;
class X11Greeter;

struct X11LockPolicy {
  bool automatic;
  bool other_controllers;
  bool operator==(const X11LockPolicy&) const = default;
};

struct X11LockRequest {
  unsigned token;
  unsigned revision;
  std::chrono::steady_clock::time_point deadline;
};

// The registered host owns the RTC peer. Its X11 devices use the current
// session's socket, never the display manager's X connection or credentials.
class X11SessionHost {
 public:
  explicit X11SessionHost(X11Greeter& session);
  ~X11SessionHost();
  bool Open(const std::string& binding);
  size_t StreamCount() const;
  bool Pump(std::vector<std::string>& disconnect);
  bool Publish(bool online, const std::vector<std::string>& controllers);
  bool TakeHostInfoChange();
  struct CaptureStatus {
    unsigned epoch;
    int slot;
  };
  CaptureStatus CurrentCapture() const;
  std::optional<X11LockPolicy> LockPolicy() const;
  bool RequestLock(const std::string& id, std::chrono::steady_clock::time_point deadline);
  std::optional<bool> TakeLockResult();
  void Detach();
  static constexpr auto kDesktopTimeout = std::chrono::seconds(30);
  enum class DesktopResult { Waiting, Attached, Rejected };
  DesktopResult AcceptDesktop();
  ScreenCapturer* Capture();
  MouseController* Mouse();
  KeyboardCapturer* Keyboard();

 private:
  struct State;
  std::unique_ptr<State> state_;
};

int RunX11GreeterAgent(const X11Greeter& greeter);

// Owned by the autostarted desktop GUI only while a login connection survives.
class X11DesktopAgent {
 public:
  static std::shared_ptr<X11DesktopAgent> Attach(std::string binding);
  ~X11DesktopAgent();
  // Returns true only if the attached desktop is still the active session.
  bool Stop();
  bool Running() const;
  bool Online() const;
  bool Changed();
  std::vector<std::string> Controllers() const;
  void Disconnect(const std::string& id);
  void DisconnectAll();
  void PublishLockPolicy(X11LockPolicy policy);
  std::optional<X11LockRequest> TakeLockRequest();
  bool CanLock(const X11LockRequest& request) const;
  void ReplyLock(const X11LockRequest& request, bool accepted);
  bool Matches(const std::string& binding) const;

 private:
  struct State;
  X11DesktopAgent(int socket, std::string binding);
  std::unique_ptr<State> state_;
};

}  // namespace crossdesk

#endif
