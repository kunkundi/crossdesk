#include "wayland_keyboard_state.h"

#include <linux/input-event-codes.h>

#include "linux_evdev_keycode.h"

namespace crossdesk {
namespace {

uint32_t ModifierFamily(int key, bool altgr) {
  switch (key) {
    case 0xA0:
    case 0xA1:
      return 1;
    case 0xA2:
    case 0xA3:
      return 2;
    case 0xA4:
    case 0xA5:
      return altgr ? 0 : 4;
    case 0x5B:
    case 0x5C:
      return 8;
    default:
      return 0;
  }
}

}  // namespace

bool WaylandKeyboardState::ShiftActive() const {
  for (const auto& [seat, snapshot] : modifiers_)
    if (snapshot.surface == surface_ && (snapshot.masks & 0x10)) return true;
  for (const auto& [id, held] : presses_)
    if (held.family == 1) return true;
  return false;
}

void WaylandKeyboardState::Release(Presses::iterator it, uint64_t order) {
  if (it == presses_.end()) return;
  if (!CapturedKeyPress<uint64_t>::IsLater(order, it->second.press.last_down)) return;
  const auto key = it->second.press.key;
  presses_.erase(it);
  if (!key.key_code) return;
  for (const auto& [id, held] : presses_)
    if (held.press.key.Id() == key.Id()) return;
  send_(key, false);
}

void WaylandKeyboardState::ReconcileSeat(uint32_t seat, uint32_t masks,
                                         uint64_t order, bool leaving) {
  // The low nibble is physically depressed, the high nibble is effective
  // (including latched and locked). An active family cannot identify a side.
  for (auto it = presses_.lower_bound({seat, 0});
       it != presses_.end() && it->first.first == seat;) {
    auto current = it++;
    auto& held = current->second;
    if (masks & held.family) held.confirmed = true;
    if (leaving || (held.confirmed && !((masks >> 4) & held.family)))
      Release(current, order);
  }
}

void WaylandKeyboardState::Observe(uint64_t surface, uint32_t seat,
                                   WaylandKeyEvent kind, uint32_t value,
                                   uint64_t order) {
  switch (kind) {
    case WaylandKeyEvent::Press:
      // A new physical press ends the old hold even if a local widget
      // consumes this press before it reaches the remote-control handler.
      if (surface == surface_) Release(presses_.find({seat, value}), order);
      [[fallthrough]];
    case WaylandKeyEvent::Repeat:
    case WaylandKeyEvent::Release:
      current_ = {surface, {seat, value}, kind, order};
      break;
    case WaylandKeyEvent::End:
      // Translation or a local widget may have consumed the window key-up.
      if (current_.kind == WaylandKeyEvent::Release &&
          current_.surface == surface_ && current_.order == order)
        Release(presses_.find(current_.id), order);
      current_ = {};
      break;
    case WaylandKeyEvent::Modifiers:
      modifiers_[seat] = {surface, value};
      if (surface == surface_) ReconcileSeat(seat, value, order, false);
      break;
    case WaylandKeyEvent::Leave:
      if (!surface || surface == surface_) ReconcileSeat(seat, 0, order, true);
      modifiers_.erase(seat);
      break;
    case WaylandKeyEvent::Keymap:
      modifiers_.erase(seat);
      for (auto& [id, held] : presses_)
        if (id.first == seat) held.confirmed = false;
      break;
  }
}

bool WaylandKeyboardState::Forward(int vk, bool down, bool altgr,
                                   const std::function<void()>& commit, bool prefer_key) {
  if (!Active() || current_.kind == WaylandKeyEvent::End) return false;
  if (current_.surface != surface_) return true;
  auto it = presses_.find(current_.id);
  if (current_.kind == WaylandKeyEvent::Release) {
    if (!down) Release(it, current_.order);
    return !down;
  }
  if (!down) return false;
  if (current_.kind == WaylandKeyEvent::Repeat) {
    if (it != presses_.end()) {
      if (it->second.press.key.key_code) send_(it->second.press.key, true);
      else if (commit) commit();
    }
    return true;
  }
  if (commit && !prefer_key) {
    presses_[current_.id] = {{{}, current_.order}, 0};
    commit();
    return true;
  }
  if (vk < 0) vk = WindowsOemKeyFromLinuxEvdev(current_.id.second);
  if (vk >= 0) {
    KeyboardKey key{vk};
    if (vk == 0x0D && current_.id.second == KEY_KPENTER) key = {vk, 0x1C, true};
    const uint32_t family = ModifierFamily(vk, altgr);
    const auto snapshot = modifiers_.find(current_.id.first);
    const bool confirmed = snapshot != modifiers_.end() &&
                           snapshot->second.surface == surface_ &&
                           (snapshot->second.masks & family);
    presses_[current_.id] = {{key, current_.order}, family, confirmed};
    send_(key, true);
  }
  return true;
}

}  // namespace crossdesk
