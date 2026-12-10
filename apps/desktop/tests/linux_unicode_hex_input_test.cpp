// Standalone build: compile with C++17 and include the Linux input and wire include directories.
#include "unicode_hex_input.h"
#include "linux_evdev_keycode.h"

#include <cstdlib>
#include <iostream>
#include <set>
#include <string>
#include <vector>

using namespace crossdesk;
static void Expect(bool ok, const char* message) {
  if (!ok) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}

int main(int argc, char** argv) {
  // Emit the exact production sequence for isolated compositor probes.
  if (argc == 3 && std::string(argv[1]) == "--emit-evdev") {
    return SendLinuxUnicodeHexInput(argv[2], [](int key, bool down) {
      const int evdev = ResolveLinuxEvdevKeycodeFromWindowsKey(key, 0, false);
      if (evdev < 0) return false;
      std::cout << evdev << ' ' << down << '\n';
      return true;
    }, [](int ms) {
      std::cout << "wait " << ms << '\n';
    }) ? 0 : 1;
  }
  std::vector<UnicodeHexKeyEvent> events;
  auto build = [&](std::string_view text) {
    events.clear();
    return ForEachLinuxUnicodeHexBatch(text, [&](const auto& batch) {
      events.insert(events.end(), batch.begin(), batch.end());
      return true;
    });
  };
  Expect(build(u8"a中🙂b"), "valid UTF-8");
  std::vector<std::string> hex;
  std::string digits;
  for (const auto& event : events) {
    if (!event.down) continue;
    if (event.key == 0x0d) { hex.push_back(digits); digits.clear(); }
    else if ((event.key >= 0x30 && event.key <= 0x39) ||
             (event.key >= 0x41 && event.key <= 0x46))
      digits += static_cast<char>(event.key);
  }
  Expect(hex == std::vector<std::string>({"61", "4E2D", "1F642", "62"}),
         "codepoints preserve order, including supplementary plane");
  const auto valid_events = events;
  for (const auto& event : events)
    Expect(ResolveLinuxEvdevKeycodeFromWindowsKey(event.key, 0, false) >= 0,
           "every generated VK maps to a Wayland physical key");
  Expect(events[0].key == 0xa2 && events[0].down &&
         events[1].key == 0xa0 && events[1].down &&
         events[2].key == 0x55 && events[2].down &&
         events[3].key == 0x55 && !events[3].down &&
         events[4].key == 0xa0 && !events[4].down &&
         events[5].key == 0xa2 && !events[5].down,
         "Ctrl+Shift+U press and release order");

  std::vector<int> waits;
  const auto send_ok = [](int, bool) { return true; };
  Expect(SendLinuxUnicodeHexInput(u8"中🙂", send_ok,
      [&](int ms) { waits.push_back(ms); }), "paced sequence");
  Expect(waits == std::vector<int>({1, 1, 10, 1, 1, 10}),
         "three batch boundaries, including final character");
  waits.clear();
  Expect(SendLinuxUnicodeHexInput("\r\n\t", send_ok,
      [&](int ms) { waits.push_back(ms); }), "paced control keys");
  Expect(waits == std::vector<int>({10, 10}), "CRLF one wait, Tab one wait");

  Expect(build(std::string(kMaxTextInputBytes, 'x')), "maximum commit accepted");
  const std::vector<std::string> invalid = {
      "\xc2\x85",
      "", std::string("x\0y", 3), "valid\xc0\xaf", "valid\xed\xa0\x80",
      "valid\xf4\x90\x80\x80", "valid\xf0\x9f", "valid\x80",
      "valid\xe2\x28\xa1", "valid\xe0\x80\xaf", "valid\xf5\x80\x80\x80",
      "\x1b", "\x7f", std::string(kMaxTextInputBytes + 1, 'a')};
  for (const auto& text : invalid) {
    int calls = 0;
    Expect(!SendLinuxUnicodeHexInput(text, [&](int, bool) {
      ++calls; return true;
    }), "invalid commit rejected");
    Expect(calls == 0, "no partial injection for invalid trailing UTF-8");
    Expect(!build(text) && events.empty(),
           "invalid input clears output");
  }
  Expect(build(u8"é\u0301👨‍👩‍👧"),
         "combining marks and ZWJ preserved");
  Expect(build("\r\n\n\t\r"), "control keys");
  Expect(events.size() == 8 && events[0].key == 0x0d &&
         events[2].key == 0x0d && events[4].key == 0x09 &&
         events[6].key == 0x0d, "CRLF is one Enter; Tab remains Tab");

  // Fail every possible call, both before and after delivery. Cleanup must
  // leave no synthetic key down, and must not replay a partially sent commit.
  for (bool delivered : {false, true}) {
    for (size_t fail = 0; fail < valid_events.size(); ++fail) {
      size_t calls = 0;
      int escapes = 0;
      std::set<int> held;
      Expect(!SendLinuxUnicodeHexInput(u8"a中🙂b", [&](int key, bool down) {
        const bool failed = calls++ == fail;
        if (!failed || delivered) {
          if (down) held.insert(key); else held.erase(key);
        }
        if (key == 0x1b && down) ++escapes;
        return !failed;
      }), "failed injection reported");
      Expect(held.empty(), "failure releases all synthetic keys");
      Expect(escapes == 1, "failure cancels unfinished composition once");
      Expect(calls <= fail + 7, "failure does not replay remaining text");
    }
  }
  std::set<int> held;
  Expect(SendLinuxUnicodeHexInput(u8"a中🙂b", [&](int key, bool down) {
    if (down) held.insert(key); else held.erase(key);
    return true;
  }) && held.empty(), "successful commit leaves no held keys");
  std::cout << "Linux Unicode hex input tests passed\n";
}
