/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DEVICE_REGISTRATION_H_
#define _DEVICE_REGISTRATION_H_

#include <memory>
#include <string>

#include "signaling_client.h"

namespace crossdesk {
class GuiRuntime;
class PeerEventHandler;

class DeviceRegistration {
 public:
  DeviceRegistration(GuiRuntime& owner, std::shared_ptr<PeerEventHandler> events);
  int Start(const std::string& diagnostics, const std::string& announcements);
  int Send(const char* data, size_t size) {
    return client_.Authenticated() ? client_.SendApplication(data, size) : -1;
  }
  void Reconnect() { client_.Reconnect(); }
  void Resume() { client_.Verify(true); }
  void Close(const std::string& device);

 private:
  using Json = nlohmann::json;
  void Receive(const std::string& wire, Json message);
  void LoggedIn(const Json& message);

  GuiRuntime& owner_;
  std::shared_ptr<PeerEventHandler> events_;
  minirtc::SignalingClient client_;
};
}  // namespace crossdesk

#endif
