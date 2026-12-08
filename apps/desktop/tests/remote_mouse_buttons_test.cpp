#include "features/input/remote_mouse_buttons.h"

#include <iostream>
#include <vector>

int main() {
  using namespace crossdesk;
  RemoteMouseButtons buttons;
  std::vector<MouseFlag> sent;
  auto send = [&](MouseFlag flag) {
    return buttons.Apply("controller", flag, [&] {
      sent.push_back(flag);
      return InputOutcome::applied;
    });
  };

  if (send(MouseFlag::back_down) != InputOutcome::applied ||
      buttons.Apply("other", MouseFlag::back_down, [&] {
        sent.push_back(MouseFlag::back_down);
        return InputOutcome::applied;
      }) != InputOutcome::ignored ||
      send(MouseFlag::back_up) != InputOutcome::applied ||
      send(MouseFlag::forward_down) != InputOutcome::applied) {
    std::cerr << "back/forward button ownership failed\n";
    return 1;
  }

  unsigned released = 0;
  if (!buttons.ReleaseController("controller", [&](unsigned mask) {
        released = mask;
        return mask;
      }) || released != 16 ||
      send(MouseFlag::forward_up) != InputOutcome::ignored || sent.size() != 3) {
    std::cerr << "back/forward release cleanup failed\n";
    return 1;
  }
  return 0;
}
