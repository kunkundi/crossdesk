/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-29
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MOBILE_GAME_INPUT_H_
#define _MOBILE_GAME_INPUT_H_

#include <remote_action.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace crossdesk::mobile_controller {

// Local UI controls shared by the three mobile bridges. Only ordinary mouse
// and keyboard events leave the controller. All calls run on its RTC queue.
enum class GameControl {
  reset = 0, stick = 1, look = 2, fire = 3, aim = 4, primary = 5, secondary = 6
};

class GameInput {
 public:
  const std::array<int, 6>& HeldKeys() const { return keys_; }

  template <typename Send>
  void Update(GameControl control, float x, float y, int binding, Send send) {
    if (!std::isfinite(x) || !std::isfinite(y)) return;
    switch (control) {
      case GameControl::reset:
        for (size_t i = 0; i < keys_.size(); ++i) SetKey(i, 0, send);
        SetButton(0, false, send);
        SetButton(1, false, send);
        remainder_x_ = remainder_y_ = 0;
        break;
      case GameControl::stick: {
        // Components are normalized to the radius. Keep a central dead zone
        // and allow diagonal movement without engaging a nearly vertical axis.
        const float threshold =
            std::max(.25f, .42f * std::max(std::abs(x), std::abs(y)));
        SetKey(0, y < -threshold ? 'W' : 0, send);
        SetKey(1, x < -threshold ? 'A' : 0, send);
        SetKey(2, y > threshold ? 'S' : 0, send);
        SetKey(3, x > threshold ? 'D' : 0, send);
        break;
      }
      case GameControl::look: {
        const float dx = Quantize(x, remainder_x_);
        const float dy = Quantize(y, remainder_y_);
        if (dx || dy) {
          RemoteAction action{};
          action.type = mouse;
          action.m = {0, 0, 0, move, true, dx, dy};
          send(action);
        }
        break;
      }
      case GameControl::fire:
      case GameControl::aim:
        SetButton(control == GameControl::aim ? 1 : 0, x != 0, send);
        break;
      case GameControl::primary:
      case GameControl::secondary:
        if (x != 0 && (binding < 1 || binding > 255)) return;
        SetKey(control == GameControl::primary ? 4 : 5, x != 0 ? binding : 0,
               send);
        break;
    }
  }

 private:
  static float Quantize(float delta, float& remainder) {
    const float value = std::clamp(delta + remainder, -kMaxRelativeMouseDelta,
                                   kMaxRelativeMouseDelta);
    // Truncating keeps a stationary axis quiet even at half a pixel.
    const float whole = std::trunc(value);
    remainder = value - whole;
    return whole;
  }

  template <typename Send>
  void SetKey(size_t slot, int key, Send& send) {
    const int old = keys_[slot];
    if (old == key) return;
    keys_[slot] = 0;
    auto edge = [&](int code, KeyFlag flag) {
      if (code && std::find(keys_.begin(), keys_.end(), code) == keys_.end()) {
        RemoteAction action{};
        action.type = keyboard;
        action.k = {static_cast<size_t>(code), 0, false, flag};
        send(action);
      }
    };
    edge(old, key_up);
    edge(key, key_down);
    keys_[slot] = key;
  }

  template <typename Send>
  void SetButton(size_t slot, bool down, Send& send) {
    if (buttons_[slot] == down) return;
    buttons_[slot] = down;
    RemoteAction action{};
    action.type = mouse;
    const auto flag = slot == 0 ? (down ? left_down : left_up)
                                : (down ? right_down : right_up);
    action.m = {0, 0, 0, flag, true, 0, 0};
    send(action);
  }

  std::array<int, 6> keys_{};
  std::array<bool, 2> buttons_{};
  float remainder_x_ = 0;
  float remainder_y_ = 0;
};

}  // namespace crossdesk::mobile_controller

#endif
