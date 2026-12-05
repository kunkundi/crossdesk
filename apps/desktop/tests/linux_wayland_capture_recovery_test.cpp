#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "features/input/remote_mouse_buttons.h"
#include "wayland_capture_recovery.h"

namespace {

using namespace crossdesk;

void Expect(bool value, const char* message) {
  if (!value) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}

template <typename Predicate>
bool WaitUntil(Predicate&& predicate, std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!predicate()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return true;
}

class FakeMouseController final : public MouseController {
 public:
  struct Stats {
    std::atomic<int> move_calls{0};
    std::atomic<int> button_down_calls{0};
    std::atomic<int> button_up_calls{0};
    std::atomic<int> release_calls{0};
    std::atomic<int> touch_calls{0};
    std::atomic<bool> destroyed{false};
  };

  FakeMouseController(std::shared_ptr<Stats> stats, bool wayland_pointer,
                      bool supports_touch)
      : stats_(std::move(stats)),
        wayland_pointer_(wayland_pointer),
        supports_touch_(supports_touch) {}

  int Init(std::vector<DisplayInfo>) override { return 0; }

  int Destroy() override {
    destroyed_ = true;
    stats_->destroyed.store(true);
    return 0;
  }

  int SendMouseCommand(RemoteAction action, int) override {
    if (portal_dead.load()) return -3;
    if (action.type != ControlType::mouse) return 0;
    switch (action.m.flag) {
      case MouseFlag::move:
        ++stats_->move_calls;
        return 0;
      case MouseFlag::left_down:
        pressed_buttons_ |= 1u;
        ++stats_->button_down_calls;
        return 0;
      case MouseFlag::left_up:
        pressed_buttons_ &= ~1u;
        ++stats_->button_up_calls;
        return 0;
      case MouseFlag::right_down:
        pressed_buttons_ |= 2u;
        ++stats_->button_down_calls;
        return 0;
      case MouseFlag::right_up:
        pressed_buttons_ &= ~2u;
        ++stats_->button_up_calls;
        return 0;
      case MouseFlag::middle_down:
        pressed_buttons_ |= 4u;
        ++stats_->button_down_calls;
        return 0;
      case MouseFlag::middle_up:
        pressed_buttons_ &= ~4u;
        ++stats_->button_up_calls;
        return 0;
      default:
        return 0;
    }
  }

  bool SupportsNativeTouch() const override { return supports_touch_; }
  bool UsesWaylandPointer() const override { return wayland_pointer_; }

  bool InjectTouch(const std::vector<TouchContact>&,
                   const DisplayInfo&) override {
    ++stats_->touch_calls;
    return !portal_dead.load();
  }

  unsigned ReleasePressedButtons(unsigned mask) override {
    ++stats_->release_calls;
    mask &= 7u;
    if (portal_dead.load()) {
      return mask & ~pressed_buttons_;
    }
    pressed_buttons_ &= ~mask;
    return mask;
  }

  std::atomic<bool> portal_dead{false};

 private:
  std::shared_ptr<Stats> stats_;
  bool wayland_pointer_ = false;
  bool supports_touch_ = false;
  bool destroyed_ = false;
  unsigned pressed_buttons_ = 0;
};

struct InputHarness {
  std::mutex mouse_mutex;
  MouseController* mouse = nullptr;
  RemoteMouseButtons buttons;
  NativeTouchSession touch;
  DisplayInfo display{nullptr, "wayland-0", true, 0, 0, 1920, 1080};
  RemoteInputDispatcher dispatcher;

  InputHarness()
      : dispatcher(
            [this](const std::string& id, const RemoteAction& action) {
              if (action.type == ControlType::touch_frame) {
                std::lock_guard<std::mutex> lock(mouse_mutex);
                if (!mouse) return InputOutcome::ignored;
                return touch.Apply(*mouse, id, display, action.contacts);
              }
              if (action.type == ControlType::mouse) {
                return buttons.Apply(id, action.m.flag, [this, &action] {
                  std::lock_guard<std::mutex> lock(mouse_mutex);
                  return (mouse && mouse->SendMouseCommand(action, 0) == 0)
                             ? InputOutcome::applied
                             : InputOutcome::failed;
                });
              }
              return InputOutcome::ignored;
            },
            [this](const std::string& id) {
              bool touch_ok = false;
              {
                std::lock_guard<std::mutex> lock(mouse_mutex);
                touch_ok = !touch.OwnedBy(id) || touch.Cancel(mouse);
              }
              const bool mouse_ok = buttons.ReleaseController(
                  id, [this](unsigned mask) { return ReleaseMask(mask); });
              return (touch_ok && mouse_ok) ? InputOutcome::applied
                                            : InputOutcome::failed;
            },
            {}, {},
            [this](const std::string& id, unsigned mask) {
              return buttons.ReleaseController(
                         id,
                         [this](unsigned m) { return ReleaseMask(m); }, mask)
                         ? InputOutcome::applied
                         : InputOutcome::failed;
            }) {}

  ~InputHarness() {
    dispatcher.Stop();
    std::lock_guard<std::mutex> lock(mouse_mutex);
    if (mouse) {
      mouse->Destroy();
      delete mouse;
      mouse = nullptr;
    }
  }

  unsigned ReleaseMask(unsigned mask) {
    std::lock_guard<std::mutex> lock(mouse_mutex);
    if (!mouse) return mask;
    return mouse->ReleasePressedButtons(mask);
  }

  void ReleaseAllButtons() {
    buttons.ReleaseAll([this](unsigned mask) { return ReleaseMask(mask); });
  }

  InputOutcome PushAndWait(const std::string& id, const RemoteAction& action) {
    auto done = std::make_shared<std::promise<InputOutcome>>();
    auto future = done->get_future();
    const auto result = dispatcher.Push(
        id, action,
        [done](InputOutcome outcome) { done->set_value(outcome); });
    Expect(result == RemoteInputDispatcher::Result::queued,
           "action should be queued");
    Expect(future.wait_for(std::chrono::seconds(2)) ==
               std::future_status::ready,
           "queued action timed out");
    return future.get();
  }
};

RemoteAction MakeMouseAction(MouseFlag flag, float x = 0.5f, float y = 0.5f) {
  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m.flag = flag;
  action.m.x = x;
  action.m.y = y;
  return action;
}

RemoteAction MakeTouchDownAction(float x = 0.25f, float y = 0.25f) {
  RemoteAction action{};
  action.type = ControlType::touch_frame;
  action.touch_display = 0;
  action.contacts.push_back({1, TouchPhase::down, x, y});
  return action;
}

void TestSingleControllerUnexpectedStopAndReconnect() {
  WaylandCaptureRetryGate gate;
  const std::vector<std::string> single_a{"ctrl-a"};

  gate.OnControllerConnected("ctrl-a");
  Expect(gate.HasUnblockedController(single_a),
         "new connection should be allowed to start capture");

  gate.OnCaptureStarted(single_a);
  gate.OnPortalRunning(single_a);

  gate.OnUnexpectedPortalStop(single_a);
  Expect(!gate.HasUnblockedController(single_a),
         "same controller session must stay blocked after unexpected stop");

  gate.OnControllerDisconnected("ctrl-a");
  Expect(!gate.HasUnblockedController(single_a),
         "disconnected controller snapshot must not trigger capture");

  gate.OnControllerConnected("ctrl-a");
  Expect(gate.HasUnblockedController(single_a),
         "reconnected controller must clear block and recover capture");
}

void TestFastReconnectRaceBeforePoll() {
  WaylandCaptureRetryGate gate;
  const std::vector<std::string> single_a{"ctrl-a"};

  gate.OnControllerConnected("ctrl-a");
  gate.OnCaptureStarted(single_a);

  // Portal dies while controller A quickly disconnects and reconnects with the
  // exact same remote_id before UpdateInteractions() polls IsWaylandPortalRunning().
  gate.OnControllerDisconnected("ctrl-a");
  gate.OnControllerConnected("ctrl-a");

  // UI tick now observes the dead portal from the previous generation while
  // ConnectedControllers() already holds {"ctrl-a"}.
  gate.OnUnexpectedPortalStop(single_a);
  Expect(gate.HasUnblockedController(single_a),
         "fast reconnect with same remote_id must not inherit old generation block");

  gate.OnCaptureStarted(single_a);
  gate.OnUnexpectedPortalStop(single_a);
  Expect(!gate.HasUnblockedController(single_a),
         "stopping again in the new generation should block only that generation");
}

void TestMultiControllerPartialDisconnectDoesNotReprompt() {
  WaylandCaptureRetryGate gate;
  const std::vector<std::string> ab{"ctrl-a", "ctrl-b"};
  const std::vector<std::string> only_a{"ctrl-a"};
  const std::vector<std::string> ac{"ctrl-a", "ctrl-c"};

  gate.OnControllerConnected("ctrl-a");
  gate.OnCaptureStarted(only_a);
  gate.OnControllerConnected("ctrl-b");
  gate.OnPortalRunning(ab);

  gate.OnUnexpectedPortalStop(ab);
  Expect(!gate.HasUnblockedController(ab),
         "both controllers in failed session must be blocked");

  // Controller B drops while controller A stays connected: must NOT re-prompt.
  gate.OnControllerDisconnected("ctrl-b");
  Expect(!gate.HasUnblockedController(only_a),
         "disconnecting one controller must not re-prompt for remaining peer");

  // Controller B reconnects later (new generation) or controller C joins: recovers.
  gate.OnControllerConnected("ctrl-c");
  Expect(gate.HasUnblockedController(ac),
         "newly connected controller should restart Wayland capture");
  gate.OnCaptureStarted(ac);

  // If a controller joins after the last OnPortalRunning tick right as the
  // portal collapses, it must not be suppressed.
  gate.OnControllerConnected("ctrl-d");
  const std::vector<std::string> acd{"ctrl-a", "ctrl-c", "ctrl-d"};
  gate.OnUnexpectedPortalStop(acd);
  Expect(gate.HasUnblockedController(acd),
         "unseen controller joining during portal failure should recover capture");
}

void TestMouseDragUnexpectedStopRecoversWithoutDeadlock() {
  InputHarness harness;
  auto stats1 = std::make_shared<FakeMouseController::Stats>();
  auto* mouse1 = new FakeMouseController(stats1, true, true);
  {
    std::lock_guard<std::mutex> lock(harness.mouse_mutex);
    harness.mouse = mouse1;
  }

  harness.dispatcher.Connect("ctrl-a");
  Expect(harness.PushAndWait("ctrl-a", MakeMouseAction(MouseFlag::left_down,
                                                       0.3f, 0.4f)) ==
             InputOutcome::applied,
         "initial drag left_down should apply");

  // Sharing stops unexpectedly while dragging.
  mouse1->portal_dead.store(true);

  // Release fails against the dead portal, blocking ctrl-a on retry.
  // Queue a subsequent move into pending_ so WaitIdle() would deadlock forever
  // if StopMouseController(true) were called before clearing the dead portal.
  Expect(harness.PushAndWait("ctrl-a", MakeMouseAction(MouseFlag::left_up, 0.5f,
                                                       0.5f)) ==
             InputOutcome::failed,
         "left_up on dead portal should fail");
  Expect(harness.dispatcher.Push("ctrl-a", MakeMouseAction(MouseFlag::move,
                                                           0.6f, 0.6f)) ==
             RemoteInputDispatcher::Result::queued,
         "queued move after blocked release should stay pending");
  Expect(WaitUntil([&] { return stats1->release_calls.load() >= 1 &&
                                  harness.dispatcher.HasPendingWork(); },
                   std::chrono::seconds(2)),
         "dispatcher should attempt failed cleanup retry and report pending work");

  const auto teardown_ok = ResetDeadWaylandMouseController(
      harness.mouse_mutex, harness.mouse, harness.touch,
      [&] { harness.ReleaseAllButtons(); }, harness.dispatcher);
  Expect(teardown_ok,
         "ResetDeadWaylandMouseController should tear down dead Wayland controller");
  Expect(harness.mouse == nullptr, "dead mouse pointer should be cleared");
  Expect(stats1->destroyed.load(), "dead mouse controller should be destroyed");

  // WaitIdle() must finish promptly without hanging on pending/blocked work.
  const auto idle_start = std::chrono::steady_clock::now();
  harness.dispatcher.WaitIdle();
  const auto idle_elapsed = std::chrono::steady_clock::now() - idle_start;
  Expect(idle_elapsed < std::chrono::milliseconds(500),
         "WaitIdle must finish promptly once dead Wayland controller is reset");
  Expect(!harness.dispatcher.HasPendingWork(),
         "dispatcher should have no stuck pending work after reset");

  // Also ensure a concurrent disconnect release clears stale button ownership.
  harness.dispatcher.Disconnect("ctrl-a");
  harness.dispatcher.WaitIdle();

  // Reconnect with a healthy Wayland mouse controller and verify both a second
  // controller and the reconnected controller can press/drag/release freely.
  auto stats2 = std::make_shared<FakeMouseController::Stats>();
  {
    std::lock_guard<std::mutex> lock(harness.mouse_mutex);
    harness.mouse = new FakeMouseController(stats2, true, true);
  }
  harness.ReleaseAllButtons();

  harness.dispatcher.Connect("ctrl-b");
  Expect(harness.PushAndWait("ctrl-b", MakeMouseAction(MouseFlag::left_down,
                                                       0.2f, 0.2f)) ==
             InputOutcome::applied,
         "another controller must not be blocked by stale left button ownership");
  Expect(harness.PushAndWait("ctrl-b", MakeMouseAction(MouseFlag::left_up,
                                                       0.2f, 0.2f)) ==
             InputOutcome::applied,
         "ctrl-b left_up should succeed");

  harness.dispatcher.Connect("ctrl-a");
  Expect(harness.PushAndWait("ctrl-a", MakeMouseAction(MouseFlag::move, 0.4f,
                                                       0.4f)) ==
             InputOutcome::applied,
         "reconnected ctrl-a move should apply on new controller");
  Expect(harness.PushAndWait("ctrl-a", MakeMouseAction(MouseFlag::left_down,
                                                       0.4f, 0.4f)) ==
             InputOutcome::applied,
         "reconnected ctrl-a left_down should apply on new controller");
  Expect(harness.PushAndWait("ctrl-a", MakeMouseAction(MouseFlag::left_up,
                                                       0.7f, 0.7f)) ==
             InputOutcome::applied,
         "reconnected ctrl-a left_up should apply on new controller");
  Expect(stats2->button_down_calls.load() == 2 &&
             stats2->button_up_calls.load() == 2,
         "new mouse controller should receive all post-recovery clicks");
}

void TestDisconnectDuringDragOnDeadPortalRecovers() {
  InputHarness harness;
  auto stats1 = std::make_shared<FakeMouseController::Stats>();
  auto* mouse1 = new FakeMouseController(stats1, true, true);
  {
    std::lock_guard<std::mutex> lock(harness.mouse_mutex);
    harness.mouse = mouse1;
  }

  harness.dispatcher.Connect("ctrl-a");
  Expect(harness.PushAndWait("ctrl-a", MakeMouseAction(MouseFlag::left_down,
                                                       0.2f, 0.3f)) ==
             InputOutcome::applied,
         "drag press before disconnect should apply");

  mouse1->portal_dead.store(true);
  harness.dispatcher.Disconnect("ctrl-a");
  Expect(WaitUntil([&] { return stats1->release_calls.load() >= 1 &&
                                  harness.dispatcher.HasPendingWork(); },
                   std::chrono::seconds(2)),
         "disconnect during drag on dead portal should keep controller retrying");

  Expect(ResetDeadWaylandMouseController(
             harness.mouse_mutex, harness.mouse, harness.touch,
             [&] { harness.ReleaseAllButtons(); }, harness.dispatcher),
         "dead Wayland mouse controller should reset even while disconnect retries");
  Expect(harness.mouse == nullptr, "dead mouse controller should be detached");
  Expect(stats1->destroyed.load(), "dead mouse controller should be destroyed");

  const auto idle_start = std::chrono::steady_clock::now();
  Expect(WaitUntil([&] { return !harness.dispatcher.HasPendingWork(); },
                   std::chrono::milliseconds(500)),
         "disconnect cleanup retry should unblock promptly after reset");
  harness.dispatcher.WaitIdle();
  Expect(std::chrono::steady_clock::now() - idle_start <
             std::chrono::milliseconds(500),
         "disconnect cleanup retry and idle should finish promptly after reset");

  auto stats2 = std::make_shared<FakeMouseController::Stats>();
  {
    std::lock_guard<std::mutex> lock(harness.mouse_mutex);
    harness.mouse = new FakeMouseController(stats2, true, true);
  }
  harness.ReleaseAllButtons();
  harness.dispatcher.Connect("ctrl-a");
  Expect(harness.PushAndWait("ctrl-a", MakeMouseAction(MouseFlag::left_down,
                                                       0.5f, 0.5f)) ==
             InputOutcome::applied,
         "reconnected drag controller should inject left_down on new portal");
  Expect(harness.PushAndWait("ctrl-a", MakeMouseAction(MouseFlag::left_up,
                                                       0.6f, 0.6f)) ==
             InputOutcome::applied,
         "reconnected drag controller should inject left_up on new portal");
}

void TestTouchCleanupAndNonWaylandGuard() {
  InputHarness harness;
  auto wayland_stats = std::make_shared<FakeMouseController::Stats>();
  auto* wayland_mouse = new FakeMouseController(wayland_stats, true, true);
  {
    std::lock_guard<std::mutex> lock(harness.mouse_mutex);
    harness.mouse = wayland_mouse;
  }

  harness.dispatcher.Connect("ctrl-a");
  wayland_mouse->portal_dead.store(true);
  Expect(harness.PushAndWait("ctrl-a", MakeTouchDownAction()) ==
             InputOutcome::failed,
         "touch down on dead portal should fail and queue cleanup");
  Expect(harness.touch.OwnedBy("ctrl-a"),
         "failed touch down should retain ownership until cleanup");
  Expect(WaitUntil([&] { return harness.dispatcher.HasPendingWork(); },
                   std::chrono::seconds(2)),
         "touch failure should block controller for cleanup");

  Expect(ResetDeadWaylandMouseController(
             harness.mouse_mutex, harness.mouse, harness.touch,
             [&] { harness.ReleaseAllButtons(); }, harness.dispatcher),
         "dead Wayland controller should tear down active failed touch");
  Expect(!harness.touch.OwnedBy("ctrl-a"),
         "touch ownership should be cleared on dead Wayland reset");
  Expect(WaitUntil([&] { return !harness.dispatcher.HasPendingWork(); },
                   std::chrono::milliseconds(500)),
         "touch cleanup retry should unblock cleanly");
  harness.dispatcher.WaitIdle();

  // Non-Wayland controller must NOT be torn down by ResetDeadWaylandMouseController.
  auto x11_stats = std::make_shared<FakeMouseController::Stats>();
  {
    std::lock_guard<std::mutex> lock(harness.mouse_mutex);
    harness.mouse = new FakeMouseController(x11_stats, false, false);
  }
  Expect(!ResetDeadWaylandMouseController(
             harness.mouse_mutex, harness.mouse, harness.touch,
             [&] { harness.ReleaseAllButtons(); }, harness.dispatcher),
         "non-Wayland pointer controller must not be force-reset");
  Expect(harness.mouse != nullptr && !x11_stats->destroyed.load(),
         "non-Wayland controller must stay alive");
}

}  // namespace

int main() {
  TestSingleControllerUnexpectedStopAndReconnect();
  TestFastReconnectRaceBeforePoll();
  TestMultiControllerPartialDisconnectDoesNotReprompt();
  TestMouseDragUnexpectedStopRecoversWithoutDeadlock();
  TestDisconnectDuringDragOnDeadPortalRecovers();
  TestTouchCleanupAndNonWaylandGuard();
  std::cout << "PASS: linux_wayland_capture_recovery_test\n";
  return 0;
}
