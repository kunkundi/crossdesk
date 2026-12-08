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
                                    bool proxy_remote_session) {
  if (url.empty() || !proxy_remote_session)
    return MiniRtcCreatePeerWithSignalingProxy(&params, nullptr, MiniRtcVideoCodec::H264, url.c_str());
  const MiniRtcNetworkProxy proxy{sizeof(proxy), MiniRtcNetworkProxyVersion, url.c_str(), nullptr, nullptr};
  return MiniRtcCreatePeerWithNetworkProxy(&params, nullptr, MiniRtcVideoCodec::H264, &proxy);
}
}  // namespace crossdesk::mobile_controller

#endif
