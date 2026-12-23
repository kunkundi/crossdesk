/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-23
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SYSTEM_AUDIO_STREAM_H_
#define _SYSTEM_AUDIO_STREAM_H_

#include <minirtc.h>
#include <stream_names.h>
#include <string_view>
#include <system_audio_format.h>

namespace crossdesk::system_audio {

// Host and controller peers advertise different names. Keep both wire names
// and decode only these streams as stereo, including legacy mono senders.
inline bool IsSystemStream(const char* name, size_t size) {
  if (!name) return false;
  const std::string_view id(name, size);
  return id == kHostAudioStream || id == kAudioStream;
}

inline int Register(MiniRtcPeerPtr* peer, const char* local_name) {
  if (MiniRtcSetAudioReceiveChannels(peer, kHostAudioStream, kChannels) != 0 ||
      MiniRtcSetAudioReceiveChannels(peer, kAudioStream, kChannels) != 0)
    return -1;
  return MiniRtcAddAudioStreamWithContentType(
      peer, local_name, MiniRtcAudioContentTypeStereoSystemAudio);
}

}  // namespace crossdesk::system_audio

#endif
