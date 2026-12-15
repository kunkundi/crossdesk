#include "features/devices/native_touch_session.h"

#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>

namespace crossdesk {
namespace {

// No physical input. Access to the recorded frames shares the controller lock.
class RecordingMouse final : public MouseController {
 public:
  int Init(std::vector<DisplayInfo>) override { return 0; }
  int Destroy() override { return 0; }
  int SendMouseCommand(RemoteAction, int, uint64_t) override { return 0; }
  unsigned ReleasePressedButtons(unsigned mask) override { return mask; }
  bool InjectTouch(const std::vector<TouchContact>& frame, const DisplayInfo&) override {
    frames.push_back(frame);
    changed.notify_one();
    return !(fail_refresh && frame.front().phase == TouchPhase::stationary);
  }

  bool fail_refresh = false;
  std::condition_variable changed;
  std::vector<std::vector<TouchContact>> frames;
};

bool TestStationaryContacts() {
  using namespace std::chrono_literals;
  RecordingMouse mouse;
  MouseController* controller = &mouse;
  std::mutex mutex;
  NativeTouchSession touch;
  WindowsTouchRefresh worker(mutex, touch, controller);
  std::unique_lock lock(mutex);
  const DisplayInfo display("test", 0, 0, 1920, 1080);
  const TouchContact down{1, TouchPhase::down, 0.5f, 0.4f};
  auto apply = [&](const TouchContact& contact) {
    const bool idle = !touch.NextRefresh();
    auto result = touch.Apply(*controller, "peer", display, {contact});
    if (idle && touch.NextRefresh()) worker.Arm();
    return result == InputOutcome::applied;
  };
  auto wait_for = [&](TouchPhase phase) {
    return mouse.changed.wait_for(lock, 2s, [&] {
      return !mouse.frames.empty() && mouse.frames.back().back().phase == phase;
    });
  };

  if (!apply(down) || !touch.NextRefresh()) return false;
  if (touch.Apply(mouse, "other", display, {down}) != InputOutcome::ignored) return false;
  if (!apply({2, TouchPhase::down, 0.2f, 0.3f}) || !wait_for(TouchPhase::stationary))
    return false;
  const auto& held = mouse.frames.back();
  if (held.size() != 2 || held[0].id != 1 || held[1].phase != TouchPhase::stationary ||
      held[1].x != 0.2f) return false;
  if (!apply({2, TouchPhase::up, 0.2f, 0.3f}) || !touch.NextRefresh()) return false;
  if (!apply({1, TouchPhase::up, 0.5f, 0.4f}) || touch.NextRefresh()) return false;
  const auto count = mouse.frames.size();
  touch.RefreshStationaryContacts(mouse, std::chrono::steady_clock::now() + 1s);
  if (mouse.frames.size() != count) return false;

  if (!apply(down) || !touch.Cancel(controller) || touch.NextRefresh()) return false;
  if (touch.OwnedBy("peer") || mouse.frames.back().front().phase != TouchPhase::cancel)
    return false;
  auto pen = down;
  pen.pen = PenSample{0.5f, 0, 0, 0};
  if (!apply(pen) || touch.NextRefresh() || !touch.Cancel(controller)) return false;

  mouse.fail_refresh = true;
  if (!apply(down) || !wait_for(TouchPhase::cancel) || touch.NextRefresh()) return false;
  if (touch.OwnedBy("peer")) return false;
  mouse.fail_refresh = false;
  if (!apply(down) || !wait_for(TouchPhase::stationary)) return false;
  return touch.Cancel(controller);
}

}  // namespace
}  // namespace crossdesk

int main() {
  if (crossdesk::TestStationaryContacts()) return 0;
  std::cerr << "Windows stationary contact refresh or cleanup failed\n";
  return 1;
}
