/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PEER_EVENT_HANDLER_H_
#define _PEER_EVENT_HANDLER_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "features/clipboard/clipboard_text_channels.h"
#include "minirtc.h"
#include "runtime/session_lifecycle.h"
#include "runtime/device_login.h"

namespace crossdesk {

class GuiRuntime;
class Thumbnail;
namespace lan {
struct Session;
}

// Adapts MiniRTC C callbacks to the GUI runtime.
class PeerEventHandler {
public:
  explicit PeerEventHandler(GuiRuntime &owner, std::shared_ptr<Thumbnail> incoming_history = {});

  void BindDirect(const std::shared_ptr<lan::Session>& session) {
    direct_ = session;
    direct_bound_ = true;
  }
  std::string ConnectionKey(const char* id, size_t size) const;
  std::string WireId(const std::string& key) const;
  std::string UnlockChannelBinding() const;
  bool DataAllowed() const;
  ClipboardTextChannels& ClipboardText() { return clipboard_text_; }
  DeviceLogin& Login() { return device_login_; }
  void BindIdViewer(const std::string& target) { viewer_target_ = target; }
  bool IsDirect() const { return direct_bound_; }
  void SetDirectPeer(MiniRtcPeerPtr* peer) { direct_peer_ = peer; }
  MiniRtcPeerPtr* DirectPeer() const { return direct_peer_; }
  void FlushEarlyData();
  void ApplyConnectionStatus(MiniRtcConnectionStatus status, const std::string& id,
                             int64_t connected_at = 0) {
    DispatchConnectionStatus(status, id.data(), id.size(), this, connected_at);
  }
  bool StopAcceptingIfIdle() { return callbacks_.StopAcceptingIfIdle(); }
  void StopAccepting() { callbacks_.StopAccepting(); }
  bool IsActive() const { return callbacks_.IsActive(); }
  auto EnterCallback() { return callbacks_.Enter(); }
  void Deactivate() { callbacks_.Close(); }

  static void OnReceiveVideoBuffer(const MiniRtcVideoFrame *video_frame,
                                   const char *user_id, size_t user_id_size,
                                   const char *src_id, size_t src_id_size,
                                   void *user_data);
  static void OnReceiveAudioBuffer(const char *data, size_t size,
                                   const char *user_id, size_t user_id_size,
                                   const char *src_id, size_t src_id_size,
                                   void *user_data);
  static void OnReceiveDataBuffer(const char *data, size_t size,
                                  const char *user_id, size_t user_id_size,
                                  const char *src_id, size_t src_id_size,
                                  void *user_data);
  static void OnSignalStatus(MiniRtcSignalStatus status, const char *user_id,
                             size_t user_id_size, void *user_data);
  static void OnSignalMessage(const char *message, size_t size,
                              void *user_data);
  static int OnSignalExchange(MiniRtcSignalExchangeStage stage, const char* message,
                              size_t size, char* response, size_t capacity,
                              void* user_data);
  static void OnConnectionStatus(MiniRtcConnectionStatus status, const char *user_id,
                                 size_t user_id_size, void *user_data);
  static void OnNetStatusReport(const char *client_id, size_t client_id_size,
                                MiniRtcTraversalMode mode,
                                const MiniRtcNetTrafficStats *net_traffic_stats,
                                const char *user_id, size_t user_id_size,
                                void *user_data);

private:
  static void DispatchConnectionStatus(MiniRtcConnectionStatus status, const char* id,
                                       size_t size, void* context, int64_t connected_at = 0);
  std::string HistoryControllerId(const std::string& remote_id) const;
  void RecordIncomingConnection(const std::string& remote_id, int64_t connected_at);
  static void SendClientInfo(MiniRtcPeerPtr* peer, const std::string& client_id);
  bool QueueEarlyData(const char* data, size_t size, const char* label,
                      size_t label_size);
  std::weak_ptr<lan::Session> direct_;
  bool direct_bound_ = false;
  std::string viewer_target_;
  MiniRtcPeerPtr* direct_peer_ = nullptr;
  std::mutex early_data_mutex_;
  std::vector<std::string> early_data_;
  size_t early_data_bytes_ = 0;

  GuiRuntime& owner_;
  const std::shared_ptr<Thumbnail> incoming_history_;
  bool self_hosted_ = false;
  std::string server_endpoint_;
  DeviceLogin device_login_;
  ClipboardTextChannels clipboard_text_;
  gui_detail::SessionCallbackGate callbacks_;
};

} // namespace crossdesk

#endif
