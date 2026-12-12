#ifndef CROSSDESK_F13_MOUSE_BUTTON_H_
#define CROSSDESK_F13_MOUSE_BUTTON_H_

#include <remote_action.h>

namespace crossdesk {

// Windows exposes only two X buttons. Some mouse drivers can instead report
// a third thumb button as F13. Keep its route fixed until the matching up.
class F13MouseButton {
 public:
  static constexpr int kKeyCode = 0x7C;  // VK_F13
  struct Options {
    bool enabled;
    bool group;
    bool side_buttons;
    bool relative_mouse;
  };

  bool OmitFromHeartbeat(int key) const {
    return key == kKeyCode && route_ == Route::mouse;
  }

  template <typename Send>
  bool Forward(bool down, Options options, Send send) {
    if (down) {
      if (route_ != Route::idle) return route_ == Route::mouse;  // Auto-repeat.
      route_ = options.enabled && !options.group && options.side_buttons && options.relative_mouse
                   ? Route::mouse : Route::keyboard;
    }
    const bool mapped = route_ == Route::mouse;
    if (!down) route_ = Route::idle;
    if (!mapped) return false;

    RemoteAction action{};
    action.type = ControlType::mouse;
    action.m = {};
    action.m.relative = true;  // Use the current host pointer position.
    action.m.flag = down ? MouseFlag::button6_down : MouseFlag::button6_up;
    send(action);
    return true;
  }

 private:
  enum class Route { idle, keyboard, mouse };
  Route route_ = Route::idle;
};

}  // namespace crossdesk

#endif
