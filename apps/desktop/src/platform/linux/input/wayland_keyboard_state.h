/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-05
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WAYLAND_KEYBOARD_STATE_H_
#define _WAYLAND_KEYBOARD_STATE_H_

#include <cstdint>
#include <functional>
#include <map>
#include <utility>

#include "captured_key_press.h"

namespace crossdesk {

// Matches the ordered observations in the packaged Winit Wayland backend.
enum class WaylandKeyEvent : uint32_t {
  Press,
  Repeat,
  Release,
  End,
  Modifiers,
  Leave,
  Keymap
};
using WaylandKeyObserver = void (*)(void*, uint64_t, uint32_t, WaylandKeyEvent,
                                    uint32_t, uint64_t);
extern "C" void crossdesk_set_wayland_keyboard_observer(WaylandKeyObserver,
                                                        void*);

class WaylandKeyboardState {
 public:
  using Send = std::function<void(KeyboardKey, bool)>;
  explicit WaylandKeyboardState(Send send) : send_(std::move(send)) {}

  void SetSurface(uint64_t surface) { surface_ = surface; }
  bool Active() const { return surface_ != 0; }
  void ClearPressed() { presses_.clear(); }
  bool ShiftActive() const;
  void Observe(uint64_t surface, uint32_t seat, WaylandKeyEvent kind,
               uint32_t value, uint64_t order);
  // Called only from the focused Slint handler that forwards a remote key.
  bool Forward(int vk, bool down, bool altgr,
               const std::function<void()>& commit = {}, bool prefer_key = false);

 private:
  using Id = std::pair<uint32_t, uint32_t>;  // seat, evdev code
  struct Held {
    CapturedKeyPress<uint64_t> press;
    uint32_t family;
    bool confirmed = false;
  };
  struct Snapshot {
    uint64_t surface;
    uint32_t masks;
  };
  using Presses = std::map<Id, Held>;
  void Release(Presses::iterator it, uint64_t order);
  void ReconcileSeat(uint32_t seat, uint32_t masks, uint64_t order,
                     bool leaving);

  Send send_;
  uint64_t surface_ = 0;
  struct {
    uint64_t surface = 0;
    Id id{};
    WaylandKeyEvent kind = WaylandKeyEvent::End;
    uint64_t order = 0;
  } current_;
  Presses presses_;
  std::map<uint32_t, Snapshot> modifiers_;
};

}  // namespace crossdesk

#endif
