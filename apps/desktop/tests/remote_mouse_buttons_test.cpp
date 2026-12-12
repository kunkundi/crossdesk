#include "features/input/remote_input_dispatcher.h"
#include "features/input/remote_mouse_buttons.h"

#include <iostream>
#include <vector>

int main() {
  using namespace crossdesk;
  RemoteMouseButtons buttons;
  const auto applied = [] { return InputOutcome::applied; };
  const auto failed = [] { return InputOutcome::failed; };
  if (buttons.Apply("a", back_down, applied) != InputOutcome::applied ||
      buttons.Apply("b", back_down, applied) != InputOutcome::ignored ||
      buttons.Apply("b", back_up, applied) != InputOutcome::ignored ||
      buttons.Apply("b", forward_down, applied) != InputOutcome::applied ||
      buttons.Apply("a", button6_down, applied) != InputOutcome::applied ||
      buttons.Apply("a", wheel_horizontal, applied) != InputOutcome::applied ||
      buttons.Apply("a", button6_up, failed) != InputOutcome::failed) {
    std::cerr << "Independent side button ownership failed\n";
    return 1;
  }

  std::vector<unsigned> releases;
  const auto release = [&](unsigned mask) {
    releases.push_back(mask);
    return mask;
  };
  if (!buttons.ReleaseController("a", release) ||
      buttons.Apply("a", back_up, applied) != InputOutcome::ignored ||
      !buttons.ReleaseController("b", release) ||
      releases != std::vector<unsigned>{(1u << 3) | (1u << 5), 1u << 4}) {
    std::cerr << "Disconnect did not clean up just the controller's buttons\n";
    return 1;
  }

  // A failed up must repair only that button before the next queued input.
  releases.clear();
  RemoteInputDispatcher dispatcher(
      [](const auto&, const auto&) { return InputOutcome::failed; },
      [](const auto&) { return InputOutcome::applied; }, {}, {},
      [&](const auto&, unsigned mask) {
        release(mask);
        return InputOutcome::applied;
      });
  dispatcher.Connect("a");
  RemoteAction action{};
  action.type = ControlType::mouse;
  for (auto flag : {wheel_horizontal, back_down, back_up, forward_up, button6_up}) {
    action.m.flag = flag;
    if (dispatcher.Push("a", action) != RemoteInputDispatcher::Result::queued) return 1;
  }
  dispatcher.WaitIdle();
  if (releases != std::vector<unsigned>{8u, 16u, 32u}) {
    std::cerr << "Incorrect side button release retry masks\n";
    return 1;
  }
  return 0;
}
