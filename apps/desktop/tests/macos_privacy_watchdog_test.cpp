#include "privacy_watchdog.h"

#include <chrono>
#include <iostream>

namespace {

using Clock = std::chrono::steady_clock;
using crossdesk::kPrivacyCheckLatency;
using crossdesk::kPrivacyCheckStall;

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << message << '\n';
  return false;
}

// Counts the calls so the test can tell whether the covers would be asked.
struct Covers {
  int calls = 0;
  bool protect;
  bool operator()() {
    ++calls;
    return protect;
  }
};

}  // namespace

int main() {
  using namespace std::chrono_literals;
  bool ok = true;

  // An on-time check never ends privacy, whatever the covers look like.
  Covers gone{0, false};
  ok &= Expect(!crossdesk::PrivacyChecksStopped(Clock::duration::zero(), gone),
               "privacy must survive a freshly finished check");
  ok &= Expect(!crossdesk::PrivacyChecksStopped(kPrivacyCheckLatency, gone),
               "a check at the latency bound is still on time");
  ok &= Expect(gone.calls == 0, "an on-time check must not query the covers");

  // A late check is tolerated while the covers still protect every display.
  Covers shown{0, true};
  ok &= Expect(!crossdesk::PrivacyChecksStopped(1500ms, shown),
               "a late check must keep privacy while the covers protect the desktop");
  ok &= Expect(shown.calls == 1, "a late check must query the covers");
  ok &= Expect(!crossdesk::PrivacyChecksStopped(kPrivacyCheckStall, shown),
               "a check at the stall bound is still tolerated with covers");

  // It ends privacy as soon as a display is no longer covered.
  ok &= Expect(crossdesk::PrivacyChecksStopped(kPrivacyCheckLatency + 1ms, gone),
               "a late check must end privacy without a protecting cover");
  ok &= Expect(crossdesk::PrivacyChecksStopped(kPrivacyCheckStall, gone),
               "an uncovered display must end privacy at every lateness");

  // A thread that stays late ends privacy even with the covers intact: only
  // its checks verify the session and the hidden cursor.
  ok &= Expect(crossdesk::PrivacyChecksStopped(kPrivacyCheckStall + 1ms, shown),
               "a stalled AppKit thread must end privacy despite intact covers");
  ok &= Expect(kPrivacyCheckLatency < kPrivacyCheckStall,
               "the latency bound must precede the stall bound");
  return ok ? 0 : 1;
}
