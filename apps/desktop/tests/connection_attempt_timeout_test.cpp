#include "runtime/connection_attempt_timeout.h"

#include <chrono>
#include <iostream>

namespace {

bool Check(bool passed, const char* message) {
  if (!passed) std::cerr << message << '\n';
  return passed;
}

}  // namespace

int main() {
  using crossdesk::ConnectionAttemptTimeout;
  using namespace std::chrono_literals;
  const ConnectionAttemptTimeout::Clock::time_point start{};
  const auto wait = ConnectionAttemptTimeout::kWait;
  bool ok = true;

  ConnectionAttemptTimeout login;
  ok &= Check(!login.Expire(start + wait), "An idle peer cannot expire");
  login.Arm(start);
  login.Arm(start + 10s);
  ok &= Check(!login.Expire(start + wait - 1ms), "Login expires too early");
  ok &= Check(login.Expire(start + wait), "Join retries extend the login deadline");
  login.SetSignalConnected(true, start + wait);
  ok &= Check(!login.Finish(), "A late callback reopens an expired peer");
  ok &= Check(!login.Expire(start + wait * 2), "The expired peer expires twice");

  ConnectionAttemptTimeout queued_join;
  queued_join.Arm(start);
  queued_join.SetSignalConnected(true, start + 25s);
  queued_join.SetSignalConnected(false, start + 27s);
  queued_join.SetSignalConnected(true, start + 28s);
  ok &= Check(!queued_join.Expire(start + wait), "Login must start a fresh offer deadline");
  ok &= Check(queued_join.Expire(start + 25s + wait), "Relogin extends the offer deadline");

  ConnectionAttemptTimeout online;
  online.SetSignalConnected(true, start);
  online.Arm(start);
  ok &= Check(online.Finish(), "A transport callback must be accepted before expiry");
  ok &= Check(!online.Expire(start + wait), "The transport callback must disarm expiry");
  online.Arm(start + wait + 1s);
  ok &= Check(online.Expire(start + wait * 2 + 1s), "A new join must arm a new deadline");
  return ok ? 0 : 1;
}
