#include "gui/runtime/display_subscription_retry.h"

#include <chrono>
#include <iostream>

namespace {

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << "FAIL: " << message << '\n';
  return false;
}

}  // namespace

int main() {
  using namespace std::chrono_literals;
  using Retry = crossdesk::gui_detail::DisplaySubscriptionRetry;
  using Clock = Retry::Clock;

  bool ok = true;
  Retry retry;
  const auto start = Clock::time_point{} + 100s;
  ok &= Expect(!retry.RetryDue(start + 1min, {}),
               "inactive display subscriptions must not retry");

  retry.OnSubscribed(start);
  ok &= Expect(!retry.RetryDue(start + 3999ms, {}),
               "first-frame timeout should not retry early");
  ok &= Expect(retry.RetryDue(start + 4s, {}),
               "missing first frame should trigger a retry at the timeout");

  retry.OnRetrySent(start + 4s);
  ok &= Expect(!retry.RetryDue(start + 4999ms, {}),
               "retry backoff should delay the next request");
  ok &= Expect(retry.RetryDue(start + 5s, {}),
               "first retry should use the initial one-second backoff");

  retry.OnRetrySent(start + 5s);
  ok &= Expect(!retry.RetryDue(start + 6999ms, {}),
               "exponential retry backoff should not fire early");
  ok &= Expect(retry.RetryDue(start + 7s, {}),
               "second retry should double the backoff");

  const auto frame_at = start + 7100ms;
  ok &= Expect(!retry.RetryDue(start + 8s, frame_at),
               "a frame received after subscription should clear retry pressure");
  ok &= Expect(!retry.RetryDue(frame_at + 3999ms, frame_at),
               "fresh frame activity should restart the no-frame timeout");
  ok &= Expect(retry.RetryDue(frame_at + 4s, frame_at),
               "a later stalled display should become eligible for recovery");

  Retry healthy_display, stalled_display;
  healthy_display.OnSubscribed(start);
  stalled_display.OnSubscribed(start);
  const auto healthy_frame = start + 3s;
  ok &= Expect(!healthy_display.RetryDue(healthy_frame, healthy_frame),
               "a healthy display frame should restart only its own timeout");
  ok &= Expect(stalled_display.RetryDue(start + 4s, {}),
               "a separate stalled display should still trigger recovery");
  stalled_display.OnRetrySent(start + 4s);
  ok &= Expect(!healthy_display.RetryDue(start + 6999ms, healthy_frame) &&
                   healthy_display.RetryDue(start + 7s, healthy_frame),
               "retrying one display should not reset another display's deadline");

  retry.Reset();
  ok &= Expect(!retry.RetryDue(frame_at + 1min, frame_at),
               "reset subscriptions should stop scheduled retries");

  Retry capped;
  capped.OnSubscribed(start);
  auto retry_at = start + 4s;
  for (const auto delay : {1s, 2s, 4s, 8s, 16s, 16s}) {
    ok &= Expect(capped.RetryDue(retry_at, {}),
                 "scheduled retries should remain eligible through capped backoff");
    capped.OnRetrySent(retry_at);
    retry_at += delay;
  }
  ok &= Expect(!capped.RetryDue(retry_at - 1ms, {}),
               "retry backoff should not become due before the capped interval");
  ok &= Expect(capped.RetryDue(retry_at, {}),
               "retry backoff should fire at the capped sixteen-second interval");
  capped.OnRetrySent(retry_at);
  ok &= Expect(!capped.RetryDue(retry_at + 15999ms, {}),
               "retry backoff should remain capped at sixteen seconds");
  ok &= Expect(capped.RetryDue(retry_at + 16s, {}),
               "a subscribed but stalled display should continue sparse retries");
  return ok ? 0 : 1;
}
