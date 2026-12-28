/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-28
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _REMOTE_ACTION_JSON_H_
#define _REMOTE_ACTION_JSON_H_

#include <nlohmann/json_fwd.hpp>
#include <remote_action.h>

namespace crossdesk::wire {

// Internal JSON builders for callers that add peer-specific fields before sending.
nlohmann::json ActionJson(const RemoteAction& action);
nlohmann::json DisplayJson(const HostDisplay& bounds, const RemoteDisplayBinding* stream);
void SetHostDisplays(nlohmann::json& host, nlohmann::json displays, int active,
                     uint64_t revision, uint64_t epoch, uint64_t request, bool accepted);

}  // namespace crossdesk::wire

#endif
