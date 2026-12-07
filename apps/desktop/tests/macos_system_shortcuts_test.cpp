// Changes the login session's shortcut state while it runs and restores it.
#include <ApplicationServices/ApplicationServices.h>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

#define _RD_LOG_H_
#define LOG_INFO(...) ((void)0)
#define LOG_ERROR(...) ((void)0)
#include "../src/platform/macos/input/keyboard/system_shortcuts_mac.cpp"

namespace {

bool Expect(bool condition, const char* message) {
  if (!condition) std::cerr << "FAILED: " << message << '\n';
  return condition;
}

int HotKeyMode() {
  const auto& api = crossdesk::GetApi();
  int mode = -1;
  api.get_mode(api.connection(), &mode);
  return mode;
}

bool SwitcherEnabled() {
  const auto& api = crossdesk::GetApi();
  return api.is_enabled(1) && api.is_enabled(2);
}

int PassedThroughExitCode(const crossdesk::MacSystemShortcuts& shortcuts) {
  return shortcuts.passed_through() && !crossdesk::GetApi().is_enabled(1) ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && std::strcmp(argv[1], "--exit-passed-through") == 0) {
    static crossdesk::MacSystemShortcuts leaked;
    leaked.SetPassedThrough(true);
    std::_Exit(PassedThroughExitCode(leaked));  // No destructors run.
  }
  const auto& api = crossdesk::GetApi();
  if (!api.connection || !api.get_mode || !api.set_mode || !api.is_enabled ||
      !api.set_enabled) {
    std::cerr << "SkyLight shortcut functions are missing\n";
    return 1;
  }
  crossdesk::MacSystemShortcuts::RestoreAfterExit();
  if (!SwitcherEnabled() || (HotKeyMode() & crossdesk::kHotKeyModeMask) != 0) {
    std::cerr << "Turn the system shortcuts on before running this test\n";
    return 1;
  }
  const int mode = HotKeyMode();
  bool ok = true;
  {
    crossdesk::MacSystemShortcuts shortcuts;
    shortcuts.SetPassedThrough(true);
    ok &= Expect((HotKeyMode() & crossdesk::kHotKeyModeMask) ==
                     crossdesk::kHotKeysOffButUniversalAccess,
                 "system shortcuts are off while passed through");
    ok &= Expect(!api.is_enabled(1) && !api.is_enabled(2),
                 "the app switcher is off while passed through");
    shortcuts.SetPassedThrough(false);
    ok &= Expect(HotKeyMode() == mode && SwitcherEnabled(),
                 "shortcuts are restored when no longer passed through");
    shortcuts.SetPassedThrough(true);
  }
  ok &= Expect(HotKeyMode() == mode && SwitcherEnabled(),
               "shortcuts are restored on destruction");

  // Unlike the hot key mode, the app switcher stays off after a process that
  // turned it off exits without restoring it.
  const std::string command =
      std::string("'") + argv[0] + "' --exit-passed-through";
  ok &= Expect(std::system(command.c_str()) == 0,
               "the exiting process passed shortcuts through");
  ok &= Expect(!SwitcherEnabled(), "an unclean exit leaves the switcher off");
  crossdesk::MacSystemShortcuts::RestoreAfterExit();
  ok &= Expect(SwitcherEnabled(), "the next launch turns the switcher back on");
  crossdesk::MacSystemShortcuts::RestoreAfterExit();
  ok &= Expect(SwitcherEnabled(), "restoring twice is harmless");

  if (ok) std::cout << "macOS system shortcuts: PASS\n";
  return ok ? 0 : 1;
}
