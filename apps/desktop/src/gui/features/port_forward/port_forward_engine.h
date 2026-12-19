/*
 * CrossDesk port mapping tunnel engine.
 *
 * One engine runs on each peer. The controller engine owns the local loopback
 * listeners described by the configured rules; the host engine accepts OPEN
 * requests from the authorized controller and dials the requested TCP target.
 * Frames travel over one reliable MiniRTC data stream supplied by the owner.
 */

#ifndef CROSSDESK_GUI_FEATURES_PORT_FORWARD_PORT_FORWARD_ENGINE_H_
#define CROSSDESK_GUI_FEATURES_PORT_FORWARD_PORT_FORWARD_ENGINE_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "features/port_forward/port_forward_rule.h"

namespace crossdesk {

struct PortForwardRuleStatus {
  enum class State { Disabled, Starting, Listening, Error };
  std::string rule_id;
  State state = State::Disabled;
  std::string error;
  int active_connections = 0;
  std::uint64_t total_connections = 0;
};

class PortForwardEngine {
 public:
  enum class Role { Controller, Host };
  // Returns false when the transport could not accept the frame. The engine
  // tears down the affected channel instead of silently truncating a stream.
  using SendFn =
      std::function<bool(const std::uint8_t* data, std::size_t size)>;

  PortForwardEngine(Role role, SendFn send);
  ~PortForwardEngine();
  PortForwardEngine(const PortForwardEngine&) = delete;
  PortForwardEngine& operator=(const PortForwardEngine&) = delete;

  // Controller: replaces the desired rule set. Host: ignored.
  void SetRules(const std::vector<PortForwardRule>& rules);
  // Thread-safe: queues one complete frame received from the peer.
  void Receive(const std::uint8_t* data, std::size_t size);
  // Controller: latest per-rule state snapshot. Host: empty.
  std::vector<PortForwardRuleStatus> Statuses() const;
  // Stops the worker, closes all sockets/listeners and blocks until done.
  void Shutdown();

 private:
  class Impl;
  std::shared_ptr<Impl> impl_;
};

}  // namespace crossdesk

#endif  // CROSSDESK_GUI_FEATURES_PORT_FORWARD_PORT_FORWARD_ENGINE_H_
