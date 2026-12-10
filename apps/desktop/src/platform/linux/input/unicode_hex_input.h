// GTK/IBus Unicode input, not a compositor-wide text API. Never uses clipboard.
#ifndef CROSSDESK_LINUX_UNICODE_HEX_INPUT_H_
#define CROSSDESK_LINUX_UNICODE_HEX_INPUT_H_

#include <remote_action.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <vector>

namespace crossdesk {

inline bool LinuxUnicodeHexInputEnabled() {
  static const bool enabled = [] {
    const char* value = std::getenv("CROSSDESK_WAYLAND_GTK_TEXT_INPUT");
    return value && std::string_view(value) == "1";
  }();
  return enabled;
}

// Limit the buffered key events, independently of the wire commit size.
inline constexpr std::size_t kUnicodeHexBatchSize = 256;

enum class UnicodeHexBoundary { none, shortcut, codepoint, character };

struct UnicodeHexKeyEvent {
  int key;
  bool down;
  UnicodeHexBoundary boundary = UnicodeHexBoundary::none;
};

// Validate the entire commit before sending anything. Keys are Windows VKs,
// matching SendKeyboardCommand; the platform resolves them to physical keys.
template <class Consume>
bool ForEachLinuxUnicodeHexBatch(std::string_view text, Consume consume) {
  if (text.empty() || text.size() > kMaxTextInputBytes) return false;
  std::vector<uint32_t> codepoints;
  for (std::size_t i = 0; i < text.size();) {
    const auto first = static_cast<unsigned char>(text[i++]);
    uint32_t cp = first;
    int continuation = 0;
    uint32_t minimum = 0;
    if (first >= 0xc2 && first <= 0xdf) {
      cp = first & 0x1f; continuation = 1; minimum = 0x80;
    } else if (first >= 0xe0 && first <= 0xef) {
      cp = first & 0x0f; continuation = 2; minimum = 0x800;
    } else if (first >= 0xf0 && first <= 0xf4) {
      cp = first & 0x07; continuation = 3; minimum = 0x10000;
    } else if (first >= 0x80) {
      return false;
    }
    if (i + continuation > text.size()) return false;
    while (continuation--) {
      const auto next = static_cast<unsigned char>(text[i++]);
      if ((next & 0xc0) != 0x80) return false;
      cp = (cp << 6) | (next & 0x3f);
    }
    if (cp < minimum || cp > 0x10ffff ||
        (cp >= 0xd800 && cp <= 0xdfff) ||
        (cp < 0x20 && cp != '\n' && cp != '\r' && cp != '\t') ||
        (cp >= 0x7f && cp < 0xa0)) return false;
    codepoints.push_back(cp);
  }
  std::vector<UnicodeHexKeyEvent> events;
  auto key = [&](int vk, bool down) { events.push_back({vk, down}); };
  auto tap = [&](int vk) { key(vk, true); key(vk, false); };
  bool previous_cr = false;
  for (std::size_t i = 0; i < codepoints.size(); ++i) {
    if (i && i % kUnicodeHexBatchSize == 0) {
      if (!consume(events)) return false;
      events.clear();
    }
    const auto cp = codepoints[i];
    if (cp == '\n' || cp == '\r' || cp == '\t') {
      if (!(cp == '\n' && previous_cr)) {
        tap(cp == '\t' ? 0x09 : 0x0d);
        events.back().boundary = UnicodeHexBoundary::character;
      }
      previous_cr = cp == '\r';
      continue;
    }
    previous_cr = false;
    key(0xa2, true);  // left Ctrl
    key(0xa0, true);  // left Shift
    tap(0x55);        // U
    key(0xa0, false);
    key(0xa2, false);
    events.back().boundary = UnicodeHexBoundary::shortcut;
    bool started = false;
    for (int shift = 20; shift >= 0; shift -= 4) {
      const int digit = (cp >> shift) & 0xf;
      if (!started && digit == 0 && shift != 0) continue;
      started = true;
      tap(digit < 10 ? 0x30 + digit : 0x41 + digit - 10);
    }
    events.back().boundary = UnicodeHexBoundary::codepoint;
    tap(0x0d);  // Enter commits this codepoint.
    events.back().boundary = UnicodeHexBoundary::character;
  }
  return events.empty() || consume(events);
}

// Caller serializes this transaction against ordinary remote key events.
// No retry of the commit: failure may have inserted a prefix of the text.
template <class Send, class Wait, class CanContinue, class DeferRelease>
bool SendLinuxUnicodeHexInput(std::string_view text, Send send, Wait wait,
                              CanContinue can_continue, DeferRelease defer_release) {
  std::vector<int> held;
  held.reserve(3);
  return ForEachLinuxUnicodeHexBatch(text, [&](const auto& events) {
    bool start_character = true;
    for (const auto& event : events) {
      // Stop only between complete characters. No modifier is held and there
      // is no partial composition to cancel at this boundary.
      if (start_character && !can_continue()) return false;
      start_character = event.boundary == UnicodeHexBoundary::character;

      // A failed down call may nevertheless have reached the compositor.
      if (event.down) held.push_back(event.key);
      if (!send(event.key, event.down)) {
        for (auto it = held.rbegin(); it != held.rend(); ++it) {
          if (!send(*it, false)) defer_release(*it);
        }
        // Cancel the unfinished composition without replaying its prefix.
        send(0x1b, true);
        if (!send(0x1b, false)) defer_release(0x1b);
        return false;
      }
      if (!event.down) held.pop_back();
      switch (event.boundary) {
        case UnicodeHexBoundary::shortcut:
        case UnicodeHexBoundary::codepoint:
          wait(1);
          break;
        case UnicodeHexBoundary::character:
          wait(10);
          break;
        case UnicodeHexBoundary::none:
          break;
      }
    }
    return true;
  });
}

template <class Send, class Wait>
bool SendLinuxUnicodeHexInput(std::string_view text, Send send, Wait wait) {
  return SendLinuxUnicodeHexInput(text, send, wait, [] { return true; }, [](int) {});
}

// Unpaced sequence emitter for unit tests and independent pacing probes.
template <class Send>
bool SendLinuxUnicodeHexInput(std::string_view text, Send send) {
  return SendLinuxUnicodeHexInput(text, send, [](int) {});
}

}  // namespace crossdesk
#endif
