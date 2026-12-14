/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MOBILE_ID_PROXY_H_
#define _MOBILE_ID_PROXY_H_

#include <minirtc.h>
#include <string>

namespace crossdesk::mobile_controller {
inline MiniRtcPeerPtr* CreateIdPeer(const MiniRtcParams& params, const std::string& url,
                                    bool proxy_remote_session, const char* cache_directory) {
  MiniRtcPeerPtr* peer = nullptr;
  if (url.empty() || !proxy_remote_session) {
    peer = MiniRtcCreatePeerWithSignalingProxy(&params, nullptr, MiniRtcVideoCodecH264, url.c_str());
  } else {
    const MiniRtcNetworkProxy proxy{sizeof(proxy), MiniRtcNetworkProxyVersion, url.c_str(), nullptr, nullptr};
    peer = MiniRtcCreatePeerWithNetworkProxy(&params, nullptr, MiniRtcVideoCodecH264, &proxy);
  }
  if (peer) MiniRtcSetIcePathCacheDirectory(peer, cache_directory);
  return peer;
}
}  // namespace crossdesk::mobile_controller

#endif
