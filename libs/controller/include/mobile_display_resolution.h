/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-25
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MOBILE_DISPLAY_RESOLUTION_H_
#define _MOBILE_DISPLAY_RESOLUTION_H_

#include <remote_action.h>

namespace crossdesk::mobile_controller {

// JSON keeps the bridge independent of platform-specific display types.
std::string MatchDisplayResolution(const std::string& request);

inline std::string DisplayResolutionMessage(int display_id, const std::string& display_key,
                                            int width, int height, uint32_t request_id,
                                            bool virtual_follow = false, int viewport_scale = 0,
                                            int scale_percent = 0) {
  RemoteAction action{};
  action.type = display_resolution;
  auto& change = action.resolution_change;
  change = {display_id, display_key, {width, height}, request_id, false};
  change.virtual_follow = virtual_follow;
  change.viewport_scale = viewport_scale;
  change.scale_percent = scale_percent;
  // Windows reads the VDD mode table at creation. Reserve the rotated
  // orientation and allow an existing VDD to resize in place.
  if (virtual_follow && !viewport_scale && !scale_percent)
    change.viewport_modes.push_back({height, width});
  return action.to_json();
}

}  // namespace crossdesk::mobile_controller

#endif
