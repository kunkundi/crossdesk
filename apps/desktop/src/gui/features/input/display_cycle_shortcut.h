#ifndef _DISPLAY_CYCLE_SHORTCUT_H_
#define _DISPLAY_CYCLE_SHORTCUT_H_

#include <algorithm>
#include <optional>
#include <vector>

#include "keyboard_state.h"

namespace crossdesk {

class DisplayCycleShortcut {
 public:
  static constexpr int kKey = 0x77;  // VK_F8

  static bool MatchesModifiers(const PressedKeys& pressed) {
    const auto held = [&pressed](int key) { return pressed.count({key, false}) != 0; };
    return (held(0xA2) || held(0xA3) || held(0x11)) &&  // Ctrl
           (held(0xA0) || held(0xA1) || held(0x10)) &&  // Shift
           !(held(0xA4) || held(0xA5) || held(0x12) || held(0x5B) || held(0x5C));
  }

  template <typename Request>
  bool Handle(bool down, bool new_chord, const Request& request) {
    if (!down) {
      const bool consumed = owns_key_;
      owns_key_ = false;
      return consumed;
    }
    if (!owns_key_ && new_chord) owns_key_ = request();
    return owns_key_;
  }

  void Reconcile(PressedKeys& pressed) {
    if (owns_key_) owns_key_ = pressed.erase({kKey, false}) != 0;
  }

 private:
  bool owns_key_ = false;
};

template <typename IsDetached>
std::optional<int> NextStreamDisplaySlot(const std::vector<int>& tabs, int active,
                                         const IsDetached& is_detached) {
  const auto current = std::find(tabs.begin(), tabs.end(), active);
  if (current == tabs.end() || is_detached(active)) return std::nullopt;
  for (auto next = current;;) {
    if (++next == tabs.end()) next = tabs.begin();
    if (next == current) return std::nullopt;
    if (!is_detached(*next)) return *next;
  }
}

}  // namespace crossdesk

#endif
