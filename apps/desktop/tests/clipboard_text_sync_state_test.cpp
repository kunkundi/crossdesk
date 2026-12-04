#include "clipboard_text_sync_state.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>

namespace {

constexpr size_t kMaxBytes = 128 * 1024;

bool ExpectTrue(const char* name, bool condition) {
  if (condition) {
    return true;
  }
  std::cerr << "FAIL: " << name << "\n";
  return false;
}

bool TestStartupBaselineNotPublished() {
  bool ok = true;
  crossdesk::ClipboardTextSyncState state;
  state.Reset(10);

  ok &= ExpectTrue("startup change is unchanged", state.IsUnchanged(10));
  ok &= ExpectTrue("startup change is baseline", state.IsBaseline(10));
  ok &= ExpectTrue("startup has no shareable text", !state.HasShareableText());
  ok &= ExpectTrue("startup does not sync to viewer",
                   !state.ShouldSyncToViewer("host-a", 0));

  const auto observed = state.ObserveText(10, "preexisting", false, kMaxBytes);
  ok &= ExpectTrue("observing startup change is unchanged", !observed.changed);
  ok &= ExpectTrue("observing startup change does not broadcast",
                   !observed.should_broadcast);
  return ok;
}

bool TestCopyBeforeFocusAndAcrossDisconnect() {
  bool ok = true;
  crossdesk::ClipboardTextSyncState state;
  uint64_t host_a_synced = 0;

  // Startup at change 10.
  state.Reset(10);

  // #599 Scenario 2: copy happens before any stream gains focus (change 10 -> 11).
  ok &= ExpectTrue("copy before focus is not unchanged", !state.IsUnchanged(11));
  ok &= ExpectTrue("copy before focus is not baseline", !state.IsBaseline(11));
  const auto first = state.ObserveText(11, "copied before focus", false, kMaxBytes);
  ok &= ExpectTrue("first copy changed", first.changed);
  ok &= ExpectTrue("first copy should broadcast", first.should_broadcast);
  ok &= ExpectTrue("host-a should receive first copy",
                   state.ShouldSyncToViewer("host-a", host_a_synced));
  host_a_synced = first.copy_id;
  ok &= ExpectTrue("host-a does not re-receive first copy",
                   !state.ShouldSyncToViewer("host-a", host_a_synced));

  // #599 Scenario 1: disconnect (state is NOT reset), user copies new text (11 -> 12).
  ok &= ExpectTrue("copy during disconnect is not unchanged",
                   !state.IsUnchanged(12));
  const auto second =
      state.ObserveText(12, "copied during disconnect", false, kMaxBytes);
  ok &= ExpectTrue("second copy changed", second.changed);
  ok &= ExpectTrue("second copy should broadcast", second.should_broadcast);
  ok &= ExpectTrue("second copy id advances", second.copy_id > first.copy_id);
  ok &= ExpectTrue("host-a should receive second copy after reconnect",
                   state.ShouldSyncToViewer("host-a", host_a_synced));
  return ok;
}

bool TestMultiSessionRemoteCopyForwarding() {
  bool ok = true;
  crossdesk::ClipboardTextSyncState state;
  uint64_t host_a_synced = 0;
  uint64_t host_b_synced = 0;
  uint64_t host_c_synced = 0;

  state.Reset(20);

  // #601 Scenario 1: Remote Host A sends clipboard text -> written locally (change 21).
  const uint64_t copy_id =
      state.RecordWrite(21, "hello from A", "host-a", /*shareable=*/true);
  host_a_synced = copy_id;

  ok &= ExpectTrue("post-write change is unchanged", state.IsUnchanged(21));
  ok &= ExpectTrue("remote copy is shareable", state.HasShareableText());
  ok &= ExpectTrue("origin host-a never receives echo",
                   !state.ShouldSyncToViewer("host-a", 0));
  ok &= ExpectTrue("origin host-a with stamped id does not sync",
                   !state.ShouldSyncToViewer("host-a", host_a_synced));

  // User switches focus to Host B -> forwarded without re-copying locally.
  ok &= ExpectTrue("host-b receives host-a copy on focus",
                   state.ShouldSyncToViewer("host-b", host_b_synced));
  host_b_synced = copy_id;
  ok &= ExpectTrue("host-b does not receive duplicate",
                   !state.ShouldSyncToViewer("host-b", host_b_synced));

  // User switches focus to Host C -> also receives it.
  ok &= ExpectTrue("host-c receives host-a copy on focus",
                   state.ShouldSyncToViewer("host-c", host_c_synced));
  host_c_synced = copy_id;
  ok &= ExpectTrue("host-c does not receive duplicate",
                   !state.ShouldSyncToViewer("host-c", host_c_synced));

  return ok;
}

bool TestRecopyIdenticalTextWithNewChangeCount() {
  bool ok = true;
  crossdesk::ClipboardTextSyncState state;
  uint64_t host_a_synced = 0;

  state.Reset(30);
  const auto first = state.ObserveText(31, "same text", false, kMaxBytes);
  ok &= ExpectTrue("initial copy broadcasts", first.should_broadcast);
  host_a_synced = first.copy_id;

  // #601 Scenario 2: user explicitly re-copies the exact same text (change 31 -> 32).
  const auto second = state.ObserveText(32, "same text", false, kMaxBytes);
  ok &= ExpectTrue("re-copy with new change count marks changed", second.changed);
  ok &= ExpectTrue("re-copy with new change count broadcasts",
                   second.should_broadcast);
  ok &= ExpectTrue("re-copy gets new copy id", second.copy_id != first.copy_id);
  ok &= ExpectTrue("host-a receives re-copied identical text",
                   state.ShouldSyncToViewer("host-a", host_a_synced));
  return ok;
}

bool TestNonShareableWritesNeverSyncOnFocus() {
  bool ok = true;
  crossdesk::ClipboardTextSyncState state;
  state.Reset(40);

  // Local Copy Password button uses shareable=false.
  const uint64_t pw_id =
      state.RecordWrite(41, "s3cr3t-password", "", /*shareable=*/false);
  ok &= ExpectTrue("password write returns non-zero id", pw_id != 0);
  ok &= ExpectTrue("password write is unchanged at post-write counter",
                   state.IsUnchanged(41));
  ok &= ExpectTrue("password write is not shareable", !state.HasShareableText());
  ok &= ExpectTrue("password is never synced to host-a",
                   !state.ShouldSyncToViewer("host-a", 0));

  // Inbound controller write (empty origin, shareable=false) also never relays.
  const uint64_t ctrl_id =
      state.RecordWrite(42, "from-controller", "", /*shareable=*/false);
  ok &= ExpectTrue("controller write returns non-zero id", ctrl_id > pw_id);
  ok &= ExpectTrue("controller write does not relay to host-a",
                   !state.ShouldSyncToViewer("host-a", 0));

  // Subsequent real local copy IS shareable.
  const auto local = state.ObserveText(43, "normal copy", false, kMaxBytes);
  ok &= ExpectTrue("subsequent local copy broadcasts", local.should_broadcast);
  ok &= ExpectTrue("subsequent local copy syncs to host-a",
                   state.ShouldSyncToViewer("host-a", 0));
  return ok;
}

bool TestGlobalToggleRebaselinesAndKeepsIdsMonotonic() {
  bool ok = true;
  crossdesk::ClipboardTextSyncState state;
  state.Reset(50);

  const auto before_off = state.ObserveText(51, "before off", false, kMaxBytes);
  const uint64_t host_a_synced = before_off.copy_id;

  // Global sync turned OFF, user copies private text (change 52), then turned ON.
  state.Reset(0);
  state.Reset(52);
  ok &= ExpectTrue("text copied while off is baseline", state.IsUnchanged(52));
  ok &= ExpectTrue("text copied while off is not shareable",
                   !state.HasShareableText());
  ok &= ExpectTrue("text copied while off does not sync",
                   !state.ShouldSyncToViewer("host-a", host_a_synced));

  // Next copy after re-enable (change 53) gets a strictly larger ID than before_off.
  const auto after_on = state.ObserveText(53, "after on", false, kMaxBytes);
  ok &= ExpectTrue("copy after re-enable broadcasts", after_on.should_broadcast);
  ok &= ExpectTrue("copy id remains monotonic across reset",
                   after_on.copy_id > host_a_synced);
  ok &= ExpectTrue("host-a receives copy after re-enable without id collision",
                   state.ShouldSyncToViewer("host-a", host_a_synced));
  return ok;
}

bool TestPerDeviceReenableSkipsRetroactiveText() {
  bool ok = true;
  crossdesk::ClipboardTextSyncState state;
  uint64_t host_a_synced = 0;  // disabled during copy
  uint64_t host_b_synced = 0;  // enabled during copy

  state.Reset(60);
  const auto copied = state.ObserveText(61, "copied while A disabled", false, kMaxBytes);
  ok &= ExpectTrue("copy while A disabled is observed", copied.should_broadcast);

  // SetDeviceSyncEnabled("host-a", true) stamps current_copy_id onto host-a.
  host_a_synced = state.current_copy_id();
  ok &= ExpectTrue("host-a does not get retroactive text",
                   !state.ShouldSyncToViewer("host-a", host_a_synced));
  ok &= ExpectTrue("enabled host-b still gets the text on focus",
                   state.ShouldSyncToViewer("host-b", host_b_synced));

  // Next copy reaches both host-a and host-b.
  const auto next = state.ObserveText(62, "after A re-enabled", false, kMaxBytes);
  ok &= ExpectTrue("host-a receives subsequent copy",
                   state.ShouldSyncToViewer("host-a", host_a_synced));
  ok &= ExpectTrue("host-b receives subsequent copy",
                   state.ShouldSyncToViewer("host-b", host_b_synced));
  ok &= ExpectTrue("subsequent copy id increased", next.copy_id > copied.copy_id);
  return ok;
}

bool TestNonTextAndOversizedPayloads() {
  bool ok = true;
  crossdesk::ClipboardTextSyncState state;
  state.Reset(70);

  const auto text = state.ObserveText(71, "some text", false, kMaxBytes);
  ok &= ExpectTrue("text is shareable", text.should_broadcast);

  // User copies a file or image -> ObserveNonText clears stale shareable text.
  ok &= ExpectTrue("ObserveNonText reports cleared text",
                   state.ObserveNonText(72));
  ok &= ExpectTrue("ObserveNonText clears shareable state",
                   !state.HasShareableText());
  ok &= ExpectTrue("stale text is not synced after file copy",
                   !state.ShouldSyncToViewer("host-a", 0));
  ok &= ExpectTrue("second ObserveNonText reports no text cleared",
                   !state.ObserveNonText(73));

  // Oversized text (> max_bytes) marks changed, does not broadcast, does not retain buffer.
  const std::string huge(kMaxBytes + 1, 'x');
  const auto big = state.ObserveText(74, huge, false, kMaxBytes);
  ok &= ExpectTrue("oversized text marks changed", big.changed);
  ok &= ExpectTrue("oversized text does not broadcast", !big.should_broadcast);
  ok &= ExpectTrue("oversized text is not shareable", !state.HasShareableText());
  ok &= ExpectTrue("oversized text buffer dropped on change-count backend",
                   state.current_text().empty());
  ok &= ExpectTrue("oversized change count is still tracked",
                   state.IsUnchanged(74));
  return ok;
}

bool TestSendFailureRetrySemantics() {
  bool ok = true;
  crossdesk::ClipboardTextSyncState state;
  uint64_t host_a_synced = 0;

  state.Reset(80);
  const auto copy = state.ObserveText(81, "retry me", false, kMaxBytes);
  ok &= ExpectTrue("copy is ready for host-a",
                   state.ShouldSyncToViewer("host-a", host_a_synced));

  // Simulate send failure: host_a_synced is NOT updated.
  ok &= ExpectTrue("copy remains pending for host-a after send failure",
                   state.ShouldSyncToViewer("host-a", host_a_synced));

  // Simulate retry success.
  host_a_synced = copy.copy_id;
  ok &= ExpectTrue("copy is complete after successful retry",
                   !state.ShouldSyncToViewer("host-a", host_a_synced));
  return ok;
}

bool TestZeroChangeBackendLinuxAndHarmony() {
  bool ok = true;
  crossdesk::ClipboardTextSyncState state;
  uint64_t host_a_synced = 0;
  uint64_t host_b_synced = 0;

  // Startup on zero-change backend (Linux / HarmonyOS).
  state.Reset(0);
  ok &= ExpectTrue("zero-change starts in baseline state", state.IsBaseline(0));

  // First sample absorbs preexisting clipboard as baseline.
  const auto startup = state.ObserveText(0, "preexisting", false, kMaxBytes);
  ok &= ExpectTrue("zero-change startup not changed", !startup.changed);
  ok &= ExpectTrue("zero-change startup not broadcast", !startup.should_broadcast);
  ok &= ExpectTrue("zero-change baseline established", !state.IsBaseline(0));

  // Copy during disconnect (text differs from baseline).
  const auto after_copy = state.ObserveText(0, "new text", false, kMaxBytes);
  ok &= ExpectTrue("zero-change new text broadcasts", after_copy.should_broadcast);
  host_a_synced = after_copy.copy_id;

  // Same text polled again without external_change -> no re-broadcast.
  const auto poll_same = state.ObserveText(0, "new text", false, kMaxBytes);
  ok &= ExpectTrue("zero-change poll same text does not change", !poll_same.changed);

  // External app explicitly re-copies same text on Linux (!event.clipboard.owner).
  const auto recopy_same = state.ObserveText(0, "new text", true, kMaxBytes);
  ok &= ExpectTrue("Linux external re-copy of same text broadcasts",
                   recopy_same.should_broadcast);
  ok &= ExpectTrue("host-a receives Linux external re-copy",
                   state.ShouldSyncToViewer("host-a", host_a_synced));
  host_a_synced = recopy_same.copy_id;

  // Remote Host A writes text locally on Linux / HarmonyOS.
  const uint64_t from_a =
      state.RecordWrite(0, "remote from A", "host-a", /*shareable=*/true);
  host_a_synced = from_a;

  // HarmonyOS / own-write echo passes external_change=false -> suppressed.
  const auto own_echo = state.ObserveText(0, "remote from A", false, kMaxBytes);
  ok &= ExpectTrue("own write echo suppressed", !own_echo.changed);
  ok &= ExpectTrue("origin host-a not echoed on zero-change backend",
                   !state.ShouldSyncToViewer("host-a", host_a_synced));
  ok &= ExpectTrue("host-b receives remote text on focus switch",
                   state.ShouldSyncToViewer("host-b", host_b_synced));

  // Linux #599 Scenario 2: external change arrives before any recipient exists.
  crossdesk::ClipboardTextSyncState linux_before_focus;
  linux_before_focus.Reset(0);
  linux_before_focus.MarkZeroChangeExternalCopy();
  const auto early = linux_before_focus.ObserveText(
      0, "copied before first focus", false, kMaxBytes);
  ok &= ExpectTrue("Linux copy before first focus is not swallowed as baseline",
                   early.should_broadcast);
  return ok;
}

}  // namespace

int main() {
  bool ok = true;
  ok &= TestStartupBaselineNotPublished();
  ok &= TestCopyBeforeFocusAndAcrossDisconnect();
  ok &= TestMultiSessionRemoteCopyForwarding();
  ok &= TestRecopyIdenticalTextWithNewChangeCount();
  ok &= TestNonShareableWritesNeverSyncOnFocus();
  ok &= TestGlobalToggleRebaselinesAndKeepsIdsMonotonic();
  ok &= TestPerDeviceReenableSkipsRetroactiveText();
  ok &= TestNonTextAndOversizedPayloads();
  ok &= TestSendFailureRetrySemantics();
  ok &= TestZeroChangeBackendLinuxAndHarmony();
  return ok ? 0 : 1;
}
