/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-21
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WAKE_MANAGER_H_
#define _WAKE_MANAGER_H_

#include <chrono>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <mutex>

#include "network/lan/wake_on_lan.h"
#include "runtime/trusted_devices.h"

namespace crossdesk::wol {

struct Profile {
  Endpoint endpoint;
  std::string proxy, controller, public_key;
};

class WakeManager {
  using Clock = std::chrono::steady_clock;
  using Json = nlohmann::json;
  using SendSignal = std::function<bool(const Json&)>;

 public:
  enum class State { Idle, Sending, Waiting, Ready, Failed, Unavailable, Timeout, Invalid, Untrusted };
  // Transport threads only enqueue bounded input or read the local offer.
  void Receive(std::string server, Json message);
  void Offer(Json& host_info);
  void UseFrontendOffer(const Json& message);
  bool RefreshAdapter();
  void Learn(const std::string& server, const std::string& id, const Json& offer);

  // All other methods run on the desktop event thread.
  void Load(const std::filesystem::path& directory);
  Profile Get(const std::string& server, const std::string& id) const;
  bool Remove(const std::string& server, const std::string& id);
  std::string LocalMac() const { return local_mac_; }
  bool Select(const Endpoint& endpoint);
  State Configure(const std::string& server, const std::string& id, const std::string& self,
                  Profile profile, const TrustedDevices* trusted);
  void Start(const std::string& server, const std::string& id, const std::string& self,
             const std::string& host, unsigned port, const TrustedDevices* trusted,
             const SendSignal& send);
  void Tick(const std::string& server, const std::string& self, bool connected,
            const TrustedDevices* trusted, const SendSignal& send,
            const std::function<bool(const std::string&)>& online);
  void Cancel();
  State Status() const { return state_; }
  const std::string& Target() const { return id_; }
  bool Busy() const { return state_ == State::Sending || state_ == State::Waiting; }

 private:
  struct Incoming {
    std::string server;
    Json message;
  };
  std::mutex mutex_;
  std::deque<Incoming> inbox_;
  bool Save(const std::string& server, const std::string& id, const Profile& profile);
  Endpoint offer_;
  std::future<Diagnostics> inspection_;
  Clock::time_point inspect_at_{};
  std::string local_mac_;
  std::filesystem::path path_;
  Json records_ = Json::object();
  bool Commit(Json records, const std::string& mac);
  void Dispatch(const Json& j, const std::string& server, const std::string& self,
                const TrustedDevices* trusted, const SendSignal& send);
  std::string leased_server_, leased_device_;
  Clock::time_point refresh_{};
  bool advertised_ = false;
  std::map<std::string, Clock::time_point> seen_, cooldown_;
  std::future<bool> relay_, local_, probe_;
  std::string relay_server_, relay_device_;
  Json receipt_;
  State state_ = State::Idle;
  std::string server_, id_, request_, host_, self_;
  unsigned port_ = 0;
  Clock::time_point start_{}, next_probe_{};
};
}  // namespace crossdesk::wol

#endif
