/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DEVICE_REGISTRATION_H_
#define _DEVICE_REGISTRATION_H_

#include <memory>
#include <string>

#include "minirtc.h"

namespace crossdesk {
class GuiRuntime;
class PeerEventHandler;

class DeviceRegistration {
 public:
  DeviceRegistration(GuiRuntime& owner, std::shared_ptr<PeerEventHandler> events);
  ~DeviceRegistration();
  int Start(const std::string& diagnostics, const std::string& announcements);
  int Send(const char* data, size_t size) { return MiniRtcSendSignalMessage(peer_, data, size); }
  void Report(uint64_t epoch, MiniRtcSessionEvent event) {
    MiniRtcReportSessionEvent(peer_, epoch, event);
  }
  int Reconnect() { return MiniRtcReconnectSignal(peer_); }
  void Resume() { MiniRtcResumeSignal(peer_); }
  void Close(const std::string& device);

 private:
  std::shared_ptr<PeerEventHandler> events_;
  MiniRtcPeerPtr* peer_ = nullptr;
};
}  // namespace crossdesk

#endif
