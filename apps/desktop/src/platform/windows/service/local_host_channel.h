/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _LOCAL_HOST_CHANNEL_H_
#define _LOCAL_HOST_CHANNEL_H_

#include <windows.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <string>
#include <vector>

namespace crossdesk {

// Authenticated, local-only link between the persistent SYSTEM host and the
// console user's GUI. Service-owned RTC sessions survive frontend detachment.
// Application messages are consumed on the application's main thread.
class LocalHostChannel {
 public:
  explicit LocalHostChannel(bool server);
  ~LocalHostChannel();
  bool Connected() const { return connected_.load(); }
  uint64_t Generation() const { return generation_.load(); }
  bool Send(const nlohmann::json& message, uint64_t expected_generation = 0);
  void EnableDataPipe(uint64_t attachment);
  void OpenDataPipe(uint64_t attachment);
  void ReportPayload(const std::string& id, uint64_t epoch, const char* owner);
  // Fail pending user-session operations and reconnect without closing RTC.
  void Reconnect();
  std::vector<nlohmann::json> Receive();

 private:
  void Start();
  void Run();
  bool Authenticate(HANDLE pipe, std::string& reason) const;
  struct Packet {
    std::vector<uint8_t> bytes;
    std::string session;
    size_t audio = 0, file = 0;
    uint64_t epoch = 0;
  };
  struct Totals { uint64_t audio_tx = 0, audio_rx = 0, file_tx = 0, file_rx = 0; };
  LocalHostChannel(bool server, uint64_t data_key, ULONG owner_pid);
  bool Queue(Packet packet, uint64_t expected_generation);
  static Packet Describe(const nlohmann::json& message);
  void Pump(HANDLE pipe);
  std::shared_ptr<LocalHostChannel> StartDataLocked();
  bool QueueIncoming(nlohmann::json message, size_t size);
  void SetConnected(bool connected);
  const bool server_;
  DWORD session_ = 0;
  const uint64_t lane_key_;
  const ULONG owner_pid_;
  ULONG peer_pid_ = 0;
  uint64_t data_key_ = 0;
  std::shared_ptr<LocalHostChannel> data_pipe_;
  HANDLE stop_ = nullptr, wake_ = nullptr;
  std::thread worker_;
  std::atomic<bool> connected_{false};
  std::mutex mutex_;
  std::atomic<uint64_t> generation_{0};
  bool ever_connected_ = false, send_audio_next_ = false, retired_ = false;
  std::condition_variable space_;
  std::deque<Packet> outgoing_, audio_;
  std::map<std::pair<std::string, uint64_t>, Totals> totals_;
  std::vector<nlohmann::json> incoming_;
  size_t outgoing_bytes_ = 0, incoming_bytes_ = 0;
};

}  // namespace crossdesk

#endif