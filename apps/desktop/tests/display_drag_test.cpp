#include <iostream>
#include <tuple>
#include <vector>

#include "features/input/display_drag.h"
#include "features/input/remote_input_dispatcher.h"
#include "features/input/remote_mouse_buttons.h"

namespace {

using namespace crossdesk;
using Hit = DisplayDrag::Hit;
using Route = DisplayDrag::Route;

bool Expect(bool condition, const char* message) {
  if (!condition) std::cerr << message << '\n';
  return condition;
}

bool CheckRouting() {
  const auto frame = ContainedVideoBounds(1280, 720, 1024, 768);
  const auto first = Hit::FromClient(0, {640, 390}, 30, frame, 1);
  const auto portrait = ContainedVideoBounds(800, 800, 900, 1600);
  const auto second = Hit::FromClient(1, {400, 420}, 20, portrait, 1.5f);
  const auto edge = Hit::FromClient(1, {624.5f, 819.5f}, 20, portrait, 1.5f);
  const auto bar = Hit::FromClient(1, {100, 420}, 20, portrait, 1.5f);
  bool ok = Expect(first.point && first.point->x == .5f && first.point->y == .5f &&
                   second.point && second.point->x == .5f && second.point->y == .5f &&
                   edge.point && edge.point->x == 1 && edge.point->y == 1 && !bar.point,
                   "each window must use its own inset, frame and physical pixel size");
  DisplayDrag drag{0, 5};
  ok &= Expect(drag.Current(0, 5) && !drag.Current(1, 5) && !drag.Current(0, 6),
               "changing the input owner or display revision must invalidate the grab");
  ok &= Expect(drag.Resolve(first, false, false) == Route::Source &&
               drag.Resolve({}, false, true) == Route::Hold &&
               drag.Resolve(bar, false, false) == Route::Hold && !drag.crossed,
               "a window gap or a black bar cannot start a transfer or switch displays");
  ok &= Expect(drag.Resolve(second, false, false) == Route::Target && drag.crossed &&
               drag.Resolve({}, false, true) == Route::Hold &&
               drag.Resolve(first, true, false) == Route::Target,
               "returning to the source must keep the whole gesture on the remote desktop");
  DisplayDrag quick{1, 5};
  ok &= Expect(quick.Resolve(first, true, false) == Route::Target && quick.crossed,
               "a release without a preceding move must use the final window");
  for (bool external : {false, true}) {
    DisplayDrag files{0, 5};
    files.Resolve(second, false, false);
    ok &= Expect(files.Resolve(external ? Hit{} : bar, true, external) == Route::Cancel,
                 "an invalid drop must not move files into the last folder or start a download");
  }
  ok &= Expect(DisplayDrag{0, 5}.Resolve({}, true, true) == Route::LocalDrop &&
               DisplayDrag{0, 5}.Resolve(bar, true, false) == Route::LastPoint,
               "only an explicit external release may enter the local drop handler");
  return ok;
}

// Exercise the actual wire representation, peer input queue and controller
// ownership. Only the native operating system injection is replaced.
bool CheckDelivery(int source, int target) {
  using Event = std::tuple<MouseFlag, int, float, float>;
  std::vector<Event> injected;
  RemoteMouseButtons buttons;
  buttons.SetEnabled(true);
  unsigned released = 0;
  RemoteInputDispatcher input(
      [&](const std::string& id, const RemoteAction& action) {
        return buttons.Apply(id, action.m.flag, [&] {
          injected.emplace_back(action.m.flag, action.mouse_display, action.m.x, action.m.y);
          return InputOutcome::applied;
        });
      },
      [&](const std::string& id) {
        return buttons.ReleaseController(id, [&](unsigned mask) {
          released |= mask;
          return mask;
        }) ? InputOutcome::applied : InputOutcome::failed;
      });
  input.Connect("owner");
  input.Connect("other");
  uint64_t sequence = 0;
  const auto send = [&](const char* id, MouseFlag flag, int display, float x, float y) {
    RemoteAction event{};
    event.type = ControlType::mouse;
    event.m = {};
    event.m.flag = flag;
    event.m.x = x;
    event.m.y = y;
    event.mouse_display = display;
    event.pointer_sequence = ++sequence;
    RemoteAction decoded{};
    return decoded.from_json(event.to_json()) &&
           input.Push(id, decoded) == RemoteInputDispatcher::Result::queued;
  };
  bool ok = send("owner", left_down, source, .25f, .5f) &&
            send("other", left_up, target, .75f, .25f) &&
            send("owner", MouseFlag::move, target, .75f, .25f) &&
            send("owner", left_up, target, .75f, .25f);
  input.WaitIdle();
  ok &= Expect(injected == std::vector<Event>{{left_down, source, .25f, .5f},
                 {MouseFlag::move, target, .75f, .25f}, {left_up, target, .75f, .25f}},
               "only the original controller can release the drag on the new display");
  ok &= send("owner", left_down, source, .25f, .5f) &&
        send("owner", MouseFlag::move, target, .5f, .5f);
  input.WaitIdle();
  input.Disconnect("owner");
  input.WaitIdle();
  ok &= Expect(released == 1 && send("other", left_down, target, .5f, .5f),
               "disconnect must release the held left button");
  input.WaitIdle();
  ok &= Expect(injected.size() == 6 && std::get<0>(injected.back()) == left_down,
               "a new drag must be possible after disconnect");
  return ok;
}

}  // namespace

int main() {
  return CheckRouting() && CheckDelivery(0, 1) && CheckDelivery(1, 0) && CheckDelivery(1, 2) ? 0 : 1;
}
