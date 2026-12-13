#include "../src/platform/windows/screen_capturer/display_presence.h"

#include <cstdlib>
#include <iostream>

namespace {
using crossdesk::DisplayPresence;
using crossdesk::DisplayPresenceProbe;

void Expect(bool condition, const char* message) {
  if (!condition) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

void VerifyUnknownEmptyProbe() {
  DisplayPresenceProbe probe;
  Expect(crossdesk::HasUnknownEmptyDisplayTopology(probe),
         "failed empty topology must be recognized as unknown-empty");
  probe.query_succeeded = true;
  Expect(!crossdesk::HasUnknownEmptyDisplayTopology(probe),
         "successful empty topology is classified separately");
  probe.query_succeeded = false;
  probe.desktop_devices = 1;
  Expect(!crossdesk::HasUnknownEmptyDisplayTopology(probe),
         "an attached desktop device must prevent unknown-empty recovery");
  probe.desktop_devices = 0;
  probe.attached_monitors = 1;
  Expect(!crossdesk::HasUnknownEmptyDisplayTopology(probe),
         "an attached monitor must prevent unknown-empty recovery");
}

void VerifyVirtualDisplayRecoveryGate() {
  Expect(crossdesk::ShouldProvisionForDisplayLoss(
             DisplayPresence::unknown, false, false, true, true, true, false),
         "unknown-empty GDI fallback must request display recovery");
  Expect(!crossdesk::ShouldProvisionForDisplayLoss(
             DisplayPresence::unknown, false, false, true, true, false, false),
         "unknown-empty topology without GDI fallback must not provision");
  Expect(!crossdesk::ShouldProvisionForDisplayLoss(
             DisplayPresence::unknown, false, false, true, false, true, false),
         "ordinary unknown topology must not provision");
  Expect(!crossdesk::ShouldProvisionForDisplayLoss(
             DisplayPresence::unknown, false, true, true, true, true, false),
         "unknown-empty recovery must not start in unattended mode");
  Expect(!crossdesk::ShouldProvisionForDisplayLoss(
             DisplayPresence::unknown, false, false, false, true, true, false),
         "unknown-empty recovery must not start off the user desktop");
  Expect(crossdesk::ShouldProvisionForDisplayLoss(
             DisplayPresence::headless, false, false, true, false, false, false),
         "existing confirmed headless recovery must remain enabled");
  Expect(crossdesk::ShouldProvisionForDisplayLoss(
             DisplayPresence::unknown, true, true, false, false, false, false),
         "an owned virtual display must retain its existing recovery path");
  Expect(!crossdesk::ShouldProvisionForDisplayLoss(
             DisplayPresence::unknown, false, false, true, true, true, true),
         "a deliberate closed-panel GDI preference must be preserved");
  Expect(!crossdesk::ShouldProvisionForDisplayLoss(
             DisplayPresence::present, false, false, true, false, true, false),
         "a visible topology must not provision a replacement display");
}

void VerifyHeadlessProvisionDebounce() {
  crossdesk::HeadlessRecovery recovery;
  Expect(!recovery.ShouldProvision(100, true, false, false),
         "unknown-empty recovery must debounce the first observation");
  Expect(!recovery.ShouldProvision(1099, true, false, false),
         "unknown-empty recovery must wait for a stable topology");
  Expect(recovery.ShouldProvision(1100, true, false, false),
         "stable headless recovery must become eligible");
  recovery.Attempted(1100);
  Expect(!recovery.ShouldProvision(16099, true, false, false),
         "failed virtual display provisioning must respect retry cooldown");
  Expect(recovery.ShouldProvision(16100, true, false, false),
         "headless recovery must retry after cooldown");
  Expect(!recovery.ShouldProvision(16101, false, false, false),
         "a visible display must reset headless debounce state");
}

void VerifyGpuRetryGate() {
  constexpr uint64_t interval = 15000;
  Expect(!crossdesk::ShouldRetryGpuCaptureAfterDisplayReturn(
             false, DisplayPresence::present, true, false, false,
             30000, 0, interval),
         "GPU retry requires a previously observed empty topology");
  Expect(!crossdesk::ShouldRetryGpuCaptureAfterDisplayReturn(
             true, DisplayPresence::unknown, true, false, false,
             30000, 0, interval),
         "GPU retry requires the display topology to be visible again");
  Expect(!crossdesk::ShouldRetryGpuCaptureAfterDisplayReturn(
             true, DisplayPresence::present, false, false, false,
             30000, 0, interval),
         "GPU retry only replaces the GDI fallback");
  Expect(!crossdesk::ShouldRetryGpuCaptureAfterDisplayReturn(
             true, DisplayPresence::present, true, true, false,
             30000, 0, interval),
         "manual closed-panel GDI preference must be preserved");
  Expect(!crossdesk::ShouldRetryGpuCaptureAfterDisplayReturn(
             true, DisplayPresence::present, true, false, true,
             30000, 0, interval),
         "an owned virtual display must keep its established backend selection");
  Expect(!crossdesk::ShouldRetryGpuCaptureAfterDisplayReturn(
             true, DisplayPresence::present, true, false, false,
             5000, 4000, interval),
         "GPU retries must respect the retry interval");
  Expect(crossdesk::ShouldRetryGpuCaptureAfterDisplayReturn(
             true, DisplayPresence::present, true, false, false,
             20000, 4000, interval),
         "a visible display must retry GPU capture after the cooldown");
}

}  // namespace

int main() {
  VerifyUnknownEmptyProbe();
  VerifyVirtualDisplayRecoveryGate();
  VerifyHeadlessProvisionDebounce();
  VerifyGpuRetryGate();
  std::cout << "Windows display recovery policy passed.\n";
}
