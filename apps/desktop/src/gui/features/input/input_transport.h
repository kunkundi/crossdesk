#ifndef CROSSDESK_INPUT_TRANSPORT_H_
#define CROSSDESK_INPUT_TRANSPORT_H_

#include <remote_action.h>

namespace crossdesk {

// Ordinary absolute hover may be dropped/reordered. Game-mode motion must be
// ordered with the button edges that delimit a camera drag.
inline bool IsLossyPointerMove(const RemoteAction& action, bool game_mouse = false) {
  return action.type == ControlType::mouse && action.m.flag == MouseFlag::move &&
         !action.m.relative && !game_mouse;
}

}  // namespace crossdesk

#endif
