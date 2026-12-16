#include <cstdlib>
#include <iostream>

#include "runtime/disconnect_lock_policy.h"

int main() {
  using namespace std::chrono_literals;
  using Policy = crossdesk::DisconnectLockPolicy;
  using Request = Policy::Request;
  const Policy::Clock::time_point start{};
  const auto expect = [](bool ok, const char* message) {
    if (!ok) {
      std::cerr << message << '\n';
      std::exit(1);
    }
  };

  Policy automatic;
  automatic.Connected("a");
  automatic.Connected("b");
  automatic.Disconnected("a", true, true);
  expect(automatic.TakeRequest(true) == Request::none, "another controller is still connected");
  automatic.Disconnected("b", true, true);
  automatic.Disconnected("b", true, false);
  expect(automatic.TakeRequest(true) == Request::lock_and_sleep_displays,
         "preserve the active privacy mode across repeated disconnects");
  expect(automatic.TakeRequest(true) == Request::none, "consume the lock only once");
  automatic.Connected("a");
  automatic.Disconnected("a", true, false);
  expect(automatic.TakeRequest(true) == Request::lock, "regular lock must leave displays alone");
  automatic.Connected("a");
  automatic.Disconnected("a", false, true);
  expect(automatic.TakeRequest(true) == Request::none, "plain disconnect must restore displays");
  automatic.Connected("a");
  automatic.Disconnected("a", true, true);
  automatic.Connected("a");
  expect(automatic.TakeRequest(true) == Request::none, "reconnect cancels automatic lock");
  automatic.Disconnected("a", true, true);
  expect(automatic.TakeRequest(false) == Request::none, "respect a changed lock policy");
  expect(!automatic.ShouldCheckDisplaySleep(start), "no sleep before the OS accepts a lock");

  Policy manual;
  manual.Connected("a");
  manual.ScheduleDisplaySleep(start);
  expect(!manual.ShouldCheckDisplaySleep(start), "wait for the manual disconnect");
  manual.Disconnected("a", false);
  expect(manual.ShouldCheckDisplaySleep(start), "check after the last controller leaves");
  expect(!manual.TakeDisplaySleep(false, true, 1, start), "wait for actual lock");
  expect(!manual.ShouldCheckDisplaySleep(start + 10ms), "throttle desktop queries");
  expect(!manual.TakeDisplaySleep(true, false, 1, start + 1s), "wait for the display guard");
  expect(!manual.TakeDisplaySleep(true, true, 1, start + 2s), "allow restored displays to settle");
  expect(manual.TakeDisplaySleep(true, true, 1, start + 3s), "sleep restored displays while locked");
  expect(!manual.ShouldCheckDisplaySleep(start + 4s), "do not put displays back to sleep after wake");

  const auto settling = [&] {
    Policy pending;
    pending.ScheduleDisplaySleep(start);
    expect(!pending.TakeDisplaySleep(true, true, 1, start), "allow the lock screen to settle");
    return pending;
  };
  auto input = settling();
  expect(!input.TakeDisplaySleep(true, true, 2, start + 1s), "input cancels sleep");
  expect(!input.ShouldCheckDisplaySleep(start + 2s), "input cancellation must be permanent");
  auto unlocked = settling();
  expect(!unlocked.TakeDisplaySleep(false, true, 1, start + 1s), "unlock cancels sleep");
  expect(!unlocked.ShouldCheckDisplaySleep(start + 2s), "a later lock must not trigger sleep");
  auto reconnect = settling();
  reconnect.Connected("new");
  reconnect.Disconnected("new", false);
  expect(!reconnect.TakeDisplaySleep(true, true, 1, start + 1s), "a quick reconnect cancels sleep");
  auto expired = settling();
  expect(!expired.TakeDisplaySleep(true, true, 1, start + 11s), "discard a late lock query");
  auto changing = settling();
  expect(!changing.TakeDisplaySleep(true, false, 1, start + 1s), "display recovery resumed");
  expect(!changing.TakeDisplaySleep(true, true, 1, start + 2s), "restart the settling interval");
  expect(changing.TakeDisplaySleep(true, true, 1, start + 3s), "the layout has stabilized");
  std::cout << "Disconnect lock policy checks passed\n";
}
