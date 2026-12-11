/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "runtime/peer_transport.h"
#include <file_transfer_format.h>

#ifdef _WIN32
#include <map>
#include <mutex>
#endif

namespace crossdesk {
namespace {
using Json = nlohmann::json;
using LocalSender = std::function<bool(Json)>;
Json Bytes(const char* data, size_t size) {
  return Json::binary(std::vector<uint8_t>(data, data + size));
}
#ifdef _WIN32
std::mutex routes_mutex;
struct LocalRoute {
  std::function<bool(const std::string&)> mirrored;
  LocalSender send;
  PeerPayloadObserver native_sent;
};
std::map<MiniRtcPeerPtr*, LocalRoute> routes;
LocalSender FindLocalSender(MiniRtcPeerPtr* peer, const char* id = nullptr, size_t size = 0) {
  std::lock_guard lock(routes_mutex);
  const auto found = routes.find(peer);
  if (found == routes.end() || !found->second.send || (id && !found->second.mirrored(std::string(id, size)))) return {};
  return found->second.send;
}
void CountSend(MiniRtcPeerPtr* peer, const char* id, size_t length, bool audio, size_t bytes) {
  std::lock_guard lock(routes_mutex);
  const auto route = routes.find(peer);
  if (route != routes.end() && route->second.native_sent) route->second.native_sent(std::string(id, length), audio, bytes);
}
#else
void CountSend(MiniRtcPeerPtr*, const char*, size_t, bool, size_t) {}
LocalSender FindLocalSender(MiniRtcPeerPtr*, const char* = nullptr, size_t = 0) { return {}; }
#endif
}
#ifdef _WIN32
void BindLocalPeer(MiniRtcPeerPtr* peer, std::function<bool(const std::string&)> mirrored,
                   std::function<bool(Json)> send, PeerPayloadObserver observer) {
  std::lock_guard lock(routes_mutex);
  routes[peer] = {std::move(mirrored), std::move(send), std::move(observer)};
}
void UnbindLocalPeer(MiniRtcPeerPtr* peer) {
  std::lock_guard lock(routes_mutex);
  routes.erase(peer);
}
bool IsLocalPeer(MiniRtcPeerPtr* peer) {
  std::lock_guard lock(routes_mutex);
  const auto it = routes.find(peer);
  return it != routes.end() && bool(it->second.send);
}
#else
void BindLocalPeer(MiniRtcPeerPtr*, std::function<bool(const std::string&)>, std::function<bool(Json)>, PeerPayloadObserver) {}
void UnbindLocalPeer(MiniRtcPeerPtr*) {}
bool IsLocalPeer(MiniRtcPeerPtr*) { return false; }
#endif

int PeerSendReliableDataFrameToPeer(MiniRtcPeerPtr* peer, const char* data,
    size_t size, const char* stream, const char* id, size_t id_size) {
  if (auto send = FindLocalSender(peer, id, id_size)) {
    if (!data || !size || !stream || !id || !id_size) return -1;
    return send({{"op", "data"}, {"id", std::string(id, id_size)},
                 {"stream", stream}, {"bytes", Bytes(data, size)}}) ? 0 : -1;
  }
  const int result = MiniRtcSendReliableDataFrameToPeer(peer, data, size, stream, id, id_size);
  if (result == 0 && stream && IsFilePayload(stream, data, size)) CountSend(peer, id, id_size, false, size);
  return result;
}
int PeerSendAudioFrameToPeer(MiniRtcPeerPtr* peer, const MiniRtcAudioFrame* frame,
    const char* stream, const char* id, size_t size) {
  if (auto send = FindLocalSender(peer, id, size)) {
    if (!frame || !frame->data || !frame->size || !stream || !id || !size) return -1;
    return send({{"op", "audio"}, {"id", std::string(id, size)},
        {"stream", stream}, {"bytes", Bytes(frame->data, frame->size)}}) ? 0 : -1;
  }
  const int result = MiniRtcSendAudioFrameToPeer(peer, frame, stream, id, size);
  if (result == 0 && frame) CountSend(peer, id, size, true, frame->size);
  return result;
}
int PeerSendVideoFrameToPeer(MiniRtcPeerPtr* peer, const MiniRtcVideoFrame* frame,
    const char* stream, const char* id, size_t size) {
  // Mirrored sessions already receive video from the persistent host.
  return FindLocalSender(peer, id, size) ? 0 : MiniRtcSendVideoFrameToPeer(peer, frame, stream, id, size);
}
int PeerSendSignalMessage(MiniRtcPeerPtr* peer, const char* data, size_t size) {
  if (auto send = FindLocalSender(peer)) {
    if (!data || !size) return -1;
    return send({{"op", "signal"}, {"message", std::string(data, size)}}) ? 0 : -1;
  }
  return MiniRtcSendSignalMessage(peer, data, size);
}
int PeerReconnectSignal(MiniRtcPeerPtr* peer) {
  if (auto send = FindLocalSender(peer)) return send({{"op", "reconnect"}}) ? 0 : -1;
  return MiniRtcReconnectSignal(peer);
}
int PeerDisconnectPeerConnection(MiniRtcPeerPtr* peer, const char* host, const char* id) {
  if (auto send = FindLocalSender(peer, id, id ? std::char_traits<char>::length(id) : 0))
    return send({{"op", "disconnect"}, {"id", id}}) ? 0 : -1;
  return MiniRtcDisconnectPeerConnection(peer, host, id);
}
int PeerUpdateConnectionParams(MiniRtcPeerPtr* peer, const MiniRtcConnectionParams& params) {
  if (auto send = FindLocalSender(peer)) {
    const bool use_encoder_default =
        params.desktop_encoding_mode == MiniRtcDesktopEncodingModeEncoderDefault;
    if (MiniRtcUpdateConnectionParams(peer, &params) != 0) return -1;
    return send({{"op", "connection_settings"}, {"hardware_acceleration", params.hardware_acceleration},
                 {"av1", params.video_codec == MiniRtcVideoCodecAV1},
                 {"codec", static_cast<int>(params.video_codec)}, {"turn", static_cast<int>(params.turn_mode)},
                 {"disable_desktop_realtime_rate_control", use_encoder_default}}) ? 0 : -1;
  }
  return MiniRtcUpdateConnectionParams(peer, &params);
}
}  // namespace crossdesk
