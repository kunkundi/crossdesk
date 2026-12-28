/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-28
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_RECEIVER_H_
#define _DISPLAY_RECEIVER_H_

#include <minirtc.h>
#include <remote_display_catalog.h>
#include <stream_names.h>

#include <utility>

namespace crossdesk {

inline bool SendDisplayAction(MiniRtcPeerPtr* peer, RemoteDisplayCatalog& displays,
                              RemoteAction action, const char* stream = kControlStream) {
  return peer && displays.Send(std::move(action), [&](const std::string& bytes) {
    return MiniRtcSendReliableDataFrame(peer, bytes.data(), bytes.size(), stream) == 0;
  });
}

inline void EnableDisplayReception(MiniRtcParams& params) {
  params.enable_renegotiation = true;
}

}  // namespace crossdesk

#endif
