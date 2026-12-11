// Run the real capture thread and callback against a scripted Windows API.
// These tests never install a system hook or inject desktop input.
#include <Windows.h>

#include <array>
#include <cstdlib>
#include <functional>
#include <future>
#include <iostream>
#include <string>
#include <vector>

#include "keyboard_state.h"

namespace mock {

const HWND stream = reinterpret_cast<HWND>(1);
const HWND local = reinterpret_cast<HWND>(2);
HWND foreground = stream;
HOOKPROC callback = nullptr;
std::array<bool, 256> windows_down{};
bool raw_registered = false;
bool old_hook_expired = false;
bool leave_during_install = false;
bool ok = true;
std::string scenario;
std::vector<crossdesk::KeyboardInput> forwarded;
std::vector<std::function<void(MSG&)>> steps;
size_t next_step = 0;
std::promise<void> finished;

void Expect(bool condition, const char* message) {
  if (!condition) {
    std::cerr << "FAIL " << scenario << ": " << message << '\n';
    ok = false;
  }
}

HWND Foreground() { return foreground; }
DWORD WindowProcess(HWND, LPDWORD process) {
  *process = GetCurrentProcessId();
  return GetCurrentThreadId();
}
SHORT AsyncKey(int code) { return windows_down[code] ? SHORT(0x8000) : 0; }
HHOOK Install(int, HOOKPROC proc, HINSTANCE, DWORD) {
  callback = proc;
  if (leave_during_install) {
    foreground = local;
    leave_during_install = false;
  }
  return reinterpret_cast<HHOOK>(3);
}
BOOL Remove(HHOOK) {
  if (old_hook_expired) {
    old_hook_expired = false;
    SetLastError(ERROR_INVALID_HOOK_HANDLE);
    return FALSE;
  }
  return TRUE;
}
LRESULT NextHook(HHOOK, int, WPARAM, LPARAM) { return 0; }
UINT SendInputs(UINT count, INPUT*, int) { return count; }
UINT Registrations(PRAWINPUTDEVICE devices, PUINT count, UINT) {
  if (!devices) {
    *count = raw_registered ? 1 : 0;
    return 0;
  }
  if (!raw_registered) return 0;
  devices[0] = {1, 6, 0, nullptr};
  return 1;
}
BOOL Register(PCRAWINPUTDEVICE devices, UINT, UINT) {
  raw_registered = (devices[0].dwFlags & RIDEV_REMOVE) == 0;
  return TRUE;
}
BOOL Peek(LPMSG, HWND, UINT, UINT, UINT) { return FALSE; }
UINT_PTR Timer(HWND, UINT_PTR, UINT, TIMERPROC) { return 1; }
BOOL KillTimer(HWND, UINT_PTR) { return TRUE; }
BOOL Post(DWORD, UINT, WPARAM, LPARAM) { return TRUE; }
BOOL GetMessage(LPMSG message, HWND, UINT, UINT) {
  if (next_step == steps.size()) {
    finished.set_value();
    return 0;
  }
  *message = {};
  steps[next_step++](*message);
  return TRUE;
}
void Forward(int key, bool down, uint32_t scan, bool extended, void*) {
  forwarded.push_back({key, down, scan, extended});
}

void Event(int key, bool down, HWND window, bool should_swallow,
           bool generic_modifier = false, DWORD time = 0) {
  foreground = window;
  const UINT scan = MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX);
  DWORD vk = key;
  if (generic_modifier) {
    if (key == VK_LCONTROL || key == VK_RCONTROL) vk = VK_CONTROL;
    if (key == VK_LSHIFT || key == VK_RSHIFT) vk = VK_SHIFT;
    if (key == VK_LMENU || key == VK_RMENU) vk = VK_MENU;
  }
  const bool extended = (scan & 0xFF00) != 0 || key == VK_LEFT || key == VK_RIGHT;
  const KBDLLHOOKSTRUCT event{vk, scan & 0xFF, extended ? LLKHF_EXTENDED : 0u,
                            time, 0};
  const bool swallowed = callback(HC_ACTION, down ? WM_KEYDOWN : WM_KEYUP,
                                  reinterpret_cast<LPARAM>(&event)) != 0;
  // The hook decides whether Windows receives this edge.
  if (!swallowed) windows_down[key] = down;
  Expect(swallowed == should_swallow,
         down ? "unexpected key-down routing" : "unexpected key-up routing");
}

void Reset(int key, const std::string& name) {
  foreground = stream;
  callback = nullptr;
  windows_down.fill(false);
  raw_registered = old_hook_expired = leave_during_install = false;
  scenario = name + " key=" + std::to_string(key);
  forwarded.clear();
  steps.clear();
  next_step = 0;
  finished = std::promise<void>();
}

}  // namespace mock

// Windows declarations are already loaded. Redirect only the capture code's
// OS boundary, including the inline raw-input guard, to the scripted desktop.
#define GetForegroundWindow mock::Foreground
#define GetWindowThreadProcessId mock::WindowProcess
#define GetAsyncKeyState mock::AsyncKey
#define SetWindowsHookExW mock::Install
#define UnhookWindowsHookEx mock::Remove
#define CallNextHookEx mock::NextHook
#define SendInput mock::SendInputs
#define GetRegisteredRawInputDevices mock::Registrations
#define RegisterRawInputDevices mock::Register
#define PeekMessageW mock::Peek
#define SetTimer mock::Timer
#define KillTimer mock::KillTimer
#define PostThreadMessageW mock::Post
#define GetMessageW mock::GetMessage

// Logging is not part of the routing contract and needs no global logger here.
#define _RD_LOG_H_
#define LOG_INFO(...) ((void)0)
#define LOG_WARN(...) ((void)0)
#include "../src/platform/windows/input/keyboard/keyboard_capturer.cpp"

namespace crossdesk {
UINT SendInputOnUserDesktop(const INPUT&) { std::abort(); }
UINT SendInputOnUserDesktop(INPUT*, UINT) { std::abort(); }
}  // namespace crossdesk

namespace {

void Run(int key) {
  crossdesk::PlatformKeyboardCapturer capturer;
  auto finished = mock::finished.get_future();
  const int result = capturer.Hook(&mock::Forward, nullptr);
  mock::Expect(result == 0, "capture must start");
  if (result != 0) return;
  finished.wait();
  capturer.Unhook();
  mock::Expect(!mock::windows_down[key], "Windows modifier must be released");
  mock::Expect(!mock::forwarded.empty() && !mock::forwarded.back().is_down,
               "remote modifier must be released");
}

  std::vector<crossdesk::LocalDisplaySwitchRequest> display_switches;
  int fullscreen_requests = 0;

  bool HasForwarded(int key_code, bool is_down) {
    return std::any_of(mock::forwarded.begin(), mock::forwarded.end(),
                       [&](const auto& k) {
                         return k.key_code == key_code && k.is_down == is_down;
                       });
  }

  void RunShortcutScenario(
      const std::string& name, int display_count,
      std::function<void(crossdesk::PlatformKeyboardCapturer&)> script) {
    mock::Reset(0, name);
    fullscreen_requests = 0;
    display_switches.clear();
    crossdesk::PlatformKeyboardCapturer capturer;
    capturer.SetLocalFullscreenCallback([](void*) { ++fullscreen_requests; });
    capturer.SetLocalDisplaySwitchCallback(
        [](crossdesk::LocalDisplaySwitchRequest req, void*) {
          display_switches.push_back(req);
        });
    capturer.SetSwitchableDisplayCount(display_count);
    mock::steps.push_back([&](MSG&) { script(capturer); });
    auto finished = mock::finished.get_future();
    const int result = capturer.Hook(&mock::Forward, nullptr);
    mock::Expect(result == 0, "shortcut capture must start");
    if (result != 0) return;
    finished.wait();
    capturer.Unhook();
  }

  void ExpectSwitch(size_t index,
                    crossdesk::LocalDisplaySwitchRequest::Kind kind,
                    int slot = 0) {
    if (index >= display_switches.size()) {
      mock::Expect(false, "missing expected display switch request");
      return;
    }
    mock::Expect(display_switches[index].kind == kind,
                 "unexpected display switch kind");
    if (kind == crossdesk::LocalDisplaySwitchRequest::Kind::index) {
      mock::Expect(display_switches[index].index == slot,
                   "unexpected display switch index");
    }
  }

  void RunDisplaySwitchTests(int& scenarios) {
    // 1. Ctrl+Alt+F fullscreen still works.
    RunShortcutScenario("fullscreen Ctrl+Alt+F", 3, [&](auto&) {
      mock::Event(VK_LCONTROL, true, mock::stream, false, false, 10);
      mock::Event(VK_LMENU, true, mock::stream, true, false, 20);
      mock::Event('F', true, mock::stream, true, false, 30);
      mock::Event('F', true, mock::stream, true, false, 40);  // repeat swallowed
      mock::Event('F', false, mock::stream, true, false, 50);
      mock::Event(VK_LMENU, false, mock::stream, true, false, 60);
      mock::Event(VK_LCONTROL, false, mock::stream, false, false, 70);
    });
    mock::Expect(fullscreen_requests == 1, "fullscreen callback count");
    mock::Expect(!HasForwarded('F', true) && !HasForwarded('F', false),
                 "F must not be forwarded");
    ++scenarios;

    // 2. Ctrl+Alt+Right / Left cycle next / previous and swallow down/repeat/up.
    RunShortcutScenario("cycle displays Ctrl+Alt+Right/Left", 3, [&](auto&) {
      mock::Event(VK_LCONTROL, true, mock::stream, false, false, 10);
      mock::Event(VK_LMENU, true, mock::stream, true, false, 20);
      mock::Event(VK_RIGHT, true, mock::stream, true, false, 30);
      mock::Event(VK_RIGHT, true, mock::stream, true, false, 40);
      mock::Event(VK_RIGHT, false, mock::stream, true, false, 50);
      mock::Event(VK_LEFT, true, mock::stream, true, false, 60);
      mock::Event(VK_LEFT, false, mock::stream, true, false, 70);
      mock::Event(VK_LMENU, false, mock::stream, true, false, 80);
      mock::Event(VK_LCONTROL, false, mock::stream, false, false, 90);
    });
    mock::Expect(display_switches.size() == 2, "expected 2 cycle switches");
    ExpectSwitch(0, crossdesk::LocalDisplaySwitchRequest::Kind::next);
    ExpectSwitch(1, crossdesk::LocalDisplaySwitchRequest::Kind::previous);
    mock::Expect(!HasForwarded(VK_RIGHT, true) && !HasForwarded(VK_LEFT, true),
                 "arrow keys must not be forwarded");
    ++scenarios;

    // 3. Ctrl+Alt+1..9 and Numpad1..9 select 0-based index; out-of-range forwards.
    RunShortcutScenario("direct index Ctrl+Alt+1/3/Numpad2 and out-of-range 4",
                        3, [&](auto&) {
      mock::Event(VK_RCONTROL, true, mock::stream, false, false, 10);
      mock::Event(VK_RMENU, true, mock::stream, true, false, 20);
      mock::Event('1', true, mock::stream, true, false, 30);
      mock::Event('1', false, mock::stream, true, false, 40);
      mock::Event('3', true, mock::stream, true, false, 50);
      mock::Event('3', false, mock::stream, true, false, 60);
      mock::Event(VK_NUMPAD2, true, mock::stream, true, false, 70);
      mock::Event(VK_NUMPAD2, false, mock::stream, true, false, 80);
      mock::Event('4', true, mock::stream, true, false, 90);   // forwarded
      mock::Event('4', false, mock::stream, true, false, 100); // forwarded
      mock::Event(VK_RMENU, false, mock::stream, true, false, 110);
      mock::Event(VK_RCONTROL, false, mock::stream, false, false, 120);
    });
    mock::Expect(display_switches.size() == 3, "expected 3 valid direct switches");
    ExpectSwitch(0, crossdesk::LocalDisplaySwitchRequest::Kind::index, 0);
    ExpectSwitch(1, crossdesk::LocalDisplaySwitchRequest::Kind::index, 2);
    ExpectSwitch(2, crossdesk::LocalDisplaySwitchRequest::Kind::index, 1);
    mock::Expect(!HasForwarded('1', true) && !HasForwarded('3', true) &&
                     !HasForwarded(VK_NUMPAD2, true),
                 "valid index keys must not forward");
    mock::Expect(HasForwarded('4', true) && HasForwarded('4', false),
                 "out-of-range digit must forward");
    ++scenarios;

    // 4. Single display (count <= 1) forwards normally and triggers nothing.
    RunShortcutScenario("single display ignores switch shortcuts", 1, [&](auto&) {
      mock::Event(VK_LCONTROL, true, mock::stream, false, false, 10);
      mock::Event(VK_LMENU, true, mock::stream, true, false, 20);
      mock::Event(VK_RIGHT, true, mock::stream, true, false, 30);
      mock::Event(VK_RIGHT, false, mock::stream, true, false, 40);
      mock::Event('1', true, mock::stream, true, false, 50);
      mock::Event('1', false, mock::stream, true, false, 60);
      mock::Event(VK_LMENU, false, mock::stream, true, false, 70);
      mock::Event(VK_LCONTROL, false, mock::stream, false, false, 80);
    });
    mock::Expect(display_switches.empty(), "no switch on single display");
    mock::Expect(HasForwarded(VK_RIGHT, true) && HasForwarded('1', true),
                 "single display must forward keys");
    ++scenarios;

    // 5. AltGr (LCtrl + RAlt same timestamp) must not trigger display switch.
    RunShortcutScenario("AltGr ignored", 3, [&](auto&) {
      mock::Event(VK_LCONTROL, true, mock::stream, false, false, 100);
      mock::Event(VK_RMENU, true, mock::stream, true, false, 100);
      mock::Event('2', true, mock::stream, true, false, 110);
      mock::Event('2', false, mock::stream, true, false, 120);
      mock::Event(VK_RIGHT, true, mock::stream, true, false, 130);
      mock::Event(VK_RIGHT, false, mock::stream, true, false, 140);
      mock::Event(VK_RMENU, false, mock::stream, true, false, 150);
      mock::Event(VK_LCONTROL, false, mock::stream, false, false, 160);
    });
    mock::Expect(display_switches.empty(), "AltGr must not trigger switch");
    mock::Expect(HasForwarded('2', true) && HasForwarded(VK_RIGHT, true),
                 "AltGr keys must forward");
    ++scenarios;

    // 6. Extra modifiers (Shift or Win) must not trigger display switch.
    RunShortcutScenario("extra modifiers ignored", 3, [&](auto&) {
      mock::Event(VK_LCONTROL, true, mock::stream, false, false, 10);
      mock::Event(VK_LMENU, true, mock::stream, true, false, 20);
      mock::Event(VK_LSHIFT, true, mock::stream, true, false, 30);
      mock::Event(VK_RIGHT, true, mock::stream, true, false, 40);
      mock::Event(VK_RIGHT, false, mock::stream, true, false, 50);
      mock::Event(VK_LSHIFT, false, mock::stream, true, false, 60);
      mock::Event(VK_LMENU, false, mock::stream, true, false, 70);
      mock::Event(VK_LCONTROL, false, mock::stream, false, false, 80);
    });
    mock::Expect(display_switches.empty(), "Ctrl+Alt+Shift+Right must not switch");
    mock::Expect(HasForwarded(VK_RIGHT, true),
                 "Ctrl+Alt+Shift+Right must forward");
    ++scenarios;

    // 7. Releasing Ctrl+Alt before releasing Right still swallows Right key-up.
    RunShortcutScenario("modifiers released before trigger key-up", 3, [&](auto&) {
      mock::Event(VK_LCONTROL, true, mock::stream, false, false, 10);
      mock::Event(VK_LMENU, true, mock::stream, true, false, 20);
      mock::Event(VK_RIGHT, true, mock::stream, true, false, 30);
      mock::Event(VK_LMENU, false, mock::stream, true, false, 40);
      mock::Event(VK_LCONTROL, false, mock::stream, false, false, 50);
      mock::Event(VK_RIGHT, false, mock::stream, true, false, 60);
    });
    mock::Expect(display_switches.size() == 1, "expected 1 switch");
    mock::Expect(!HasForwarded(VK_RIGHT, true) && !HasForwarded(VK_RIGHT, false),
                 "Right key-up after modifier release must remain swallowed");
    ++scenarios;

    // 8. WindowsFullscreenShortcut InProgress(held) / Owns / Reset.
    mock::scenario = "WindowsFullscreenShortcut state helpers";
    crossdesk::WindowsFullscreenShortcut shortcut;
    bool held_keys[256]{};
    held_keys[VK_LCONTROL] = true;
    held_keys[VK_LMENU] = true;
    auto held = [&](int vk) { return vk >= 0 && vk < 256 && held_keys[vk]; };
    held_keys[VK_RIGHT] = true;
    mock::Expect(shortcut.Handle(VK_RIGHT, true, false, 20, held,
                                 [](const auto& action) {
                                   return action.kind ==
                                       crossdesk::WindowsFullscreenShortcut::ActionKind::next_display;
                                 }),
                 "shortcut handle should consume VK_RIGHT");
    mock::Expect(shortcut.Owns(VK_RIGHT), "shortcut should own VK_RIGHT");
    mock::Expect(shortcut.InProgress(held), "InProgress(held) should be true");
    held_keys[VK_RIGHT] = false;
    mock::Expect(!shortcut.InProgress(held),
                 "InProgress(held) should be false once key is up");
    shortcut.Reset();
    mock::Expect(!shortcut.InProgress() && !shortcut.Owns(VK_RIGHT),
                 "Reset should clear owned keys");
    ++scenarios;
  }

}  // namespace

int main() {
  int scenarios = 0;
  RunDisplaySwitchTests(scenarios);
  for (const int key : {VK_LCONTROL, VK_RCONTROL, VK_LSHIFT, VK_RSHIFT,
                        VK_LMENU, VK_RMENU, VK_LWIN, VK_RWIN}) {
    mock::Reset(key, "captured press and release");
    mock::steps.push_back([=](MSG&) {
      const bool exclusive = key != VK_LCONTROL && key != VK_RCONTROL;
      mock::Event(key, true, mock::stream, exclusive);
      mock::Event(key, false, mock::stream, exclusive);
    });
    Run(key);
    ++scenarios;

    for (bool leave : {false, true}) {
      mock::Reset(key, leave ? "focus changes during startup" : "inherited press");
      mock::windows_down[key] = true;
      mock::leave_during_install = leave;
      mock::steps.push_back([=](MSG&) {
        if (leave) mock::Expect(mock::forwarded.empty(),
                               "startup must not forward background modifiers");
        mock::Event(key, false, mock::stream, false, true);
      });
      Run(key);
      ++scenarios;
    }

    for (bool background : {false, true}) {
      // 0: normal renewal, 1: raw input resumed, 2: hook silently expired.
      for (int recovery = 0; recovery < 3; ++recovery) {
        mock::Reset(key, std::string(background ? "background" : "foreground") +
                            " renewal=" + std::to_string(recovery));
        if (!background) mock::windows_down[key] = true;
        mock::steps.push_back([=](MSG& message) {
          if (background) mock::Event(key, true, mock::local, false);
          mock::raw_registered = recovery == 1;
          mock::old_hook_expired = recovery == 2;
          message.message = WM_TIMER;
          message.wParam = 1;
        });
        mock::steps.push_back([=](MSG&) {
          if (background) mock::Expect(mock::forwarded.empty(),
                                       "recovery must not forward background modifiers");
          mock::Event(key, false, mock::stream, false, true);
        });
        Run(key);
        ++scenarios;
      }
    }

    mock::Reset(key, "press missed while hook was unavailable");
    mock::steps.push_back([=](MSG& message) {
      mock::foreground = mock::local;
      mock::windows_down[key] = true;
      mock::old_hook_expired = true;
      message.message = WM_TIMER;
      message.wParam = 1;
    });
    mock::steps.push_back([=](MSG&) {
      mock::Expect(mock::forwarded.empty(),
                   "recovered background press must not be forwarded yet");
      mock::Event(key, false, mock::stream, false);
    });
    Run(key);
    ++scenarios;
  }
  std::cout << scenarios << " keyboard capture scenarios: "
            << (mock::ok ? "PASS" : "FAIL") << '\n';
  return mock::ok ? 0 : 1;
}
