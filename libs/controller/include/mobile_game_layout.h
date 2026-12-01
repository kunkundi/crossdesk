/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-29
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MOBILE_GAME_LAYOUT_H_
#define _MOBILE_GAME_LAYOUT_H_

#include <string>

namespace crossdesk::mobile_controller {

// Takes a JSON request with the saved library and viewport width/height (w/h)
// in logical points. Optionally applies a profile or control edit first.
// Control 1 is the stick, 2 is reserved for camera motion, and actions start at
// 3. Action bindings are keyboard VKs or -1/-2/-3 for left/right/middle mouse.
// A "resize" edit sets one control's "size" as a percentage of its default.
// Projected controls include that percentage and the hit/draw radius in points.
// The result also includes minSize, maxSize, editor choices and the updated library.
// Only "saved" belongs in device preferences.
std::string UpdateGameLayout(const std::string& request);
inline constexpr int kGameButtonLimit = 12;

}  // namespace crossdesk::mobile_controller

#endif
