#include "features/port_forward/port_forward_engine.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

#include <asio.hpp>

#include "features/port_forward/port_forward_protocol.h"

namespace crossdesk {
namespace pf = port_forward;
namespace {
using asio::ip::tcp;
using asio::steady_timer;
}  // namespace

class PortForwardEngine::Impl : public std::enable_shared_from_this<Impl> {
 public:
  Impl(Role role, SendFn send)
      : role_(role),
        send_(std::move(send)),
        work_(asio::make_work_guard(io_)) {}

  ~Impl() { Join(); }

  void Start() {
    auto self = shared_from_this();
    thread_ = std::thread([self] { self->Run(); });
  }

  bool Stopping() const { return stopping_.load(); }

  void Post(std::function<void(Impl&)> task) {
    if (stopping_.load()) return;
    // Weak capture: handlers queued behind the stop request must not keep the
    // io_context (and its owning Impl) alive in a reference cycle.
    std::weak_ptr<Impl> weak = weak_from_this();
    asio::post(io_, [weak, task = std::move(task)]() {
      auto self = weak.lock();
      if (!self || self->stopped_.load() || self->stopping_.load()) return;
      task(*self);
    });
  }

  void RequestStop() {
    bool expected = false;
    if (!stopping_.compare_exchange_strong(expected, true)) return;
    auto self = shared_from_this();
    asio::post(io_, [self] {
      self->ShutdownOnIo();
      self->io_.stop();
    });
  }

  void Join() {
    if (thread_.joinable()) thread_.join();
  }

  std::vector<PortForwardRuleStatus> StatusesSnapshot() const {
    std::lock_guard lock(status_mutex_);
    return statuses_;
  }

  void ApplyRules(std::vector<PortForwardRule> rules) {
    if (role_ != Role::Controller || stopping_.load()) return;
    std::vector<PortForwardRule> filtered;
    std::set<std::uint16_t> ports;
    for (auto& rule : rules) {
      if (!ValidatePortForwardRule(rule).empty()) continue;
      if (!ports.insert(rule.local_port).second) continue;
      filtered.push_back(std::move(rule));
    }

    for (const auto& old : rules_) {
      const auto found = std::find_if(
          filtered.begin(), filtered.end(),
          [&old](const PortForwardRule& rule) { return rule.id == old.id; });
      const bool removed = found == filtered.end();
      const bool changed =
          removed || !found->enabled || !old.enabled ||
          found->local_port != old.local_port ||
          found->remote_host != old.remote_host ||
          found->remote_port != old.remote_port;
      if (old.enabled && changed) {
        CloseListener(old.id);
        CloseChannelsForRule(old.id, "rule_changed");
        last_attempt_.erase(old.id);
      }
      if (removed) {
        internal_.erase(old.id);
        last_attempt_.erase(old.id);
      }
    }
    rules_ = std::move(filtered);
    for (const auto& rule : rules_) {
      if (!rule.enabled) {
        last_attempt_.erase(rule.id);
        auto& status = internal_[rule.id];
        status.state = PortForwardRuleStatus::State::Disabled;
        status.error.clear();
        continue;
      }
      if (listeners_.count(rule.id) != 0) continue;
      const std::string attempt_key =
          std::to_string(rule.local_port) + "|" + rule.remote_host + "|" +
          std::to_string(rule.remote_port);
      const auto previous = last_attempt_.find(rule.id);
      const auto status = internal_.find(rule.id);
      if (previous != last_attempt_.end() && previous->second == attempt_key &&
          status != internal_.end() &&
          status->second.state == PortForwardRuleStatus::State::Error)
        continue;
      last_attempt_[rule.id] = attempt_key;
      StartRule(rule);
    }
    PublishStatus();
  }

  void HandleFrame(pf::Frame frame) {
    if (stopping_.load()) return;
    switch (frame.type) {
      case pf::FrameType::Open:
        HandleOpen(std::move(frame));
        break;
      case pf::FrameType::OpenOk:
        HandleOpenOk(frame.channel);
        break;
      case pf::FrameType::OpenError:
        HandleOpenError(frame.channel, PayloadCode(frame.payload));
        break;
      case pf::FrameType::Data:
        HandleData(frame.channel, std::move(frame.payload));
        break;
      case pf::FrameType::Window:
        HandleWindow(frame.channel, frame.payload);
        break;
      case pf::FrameType::Fin:
        HandleFin(frame.channel);
        break;
      case pf::FrameType::Reset:
        HandleReset(frame.channel);
        break;
    }
  }

 private:
  static constexpr std::size_t kMaxChannels = 64;

  struct Channel {
    explicit Channel(asio::io_context& io) : socket(io), timer(io) {}
    enum class State { Opening, Connecting, Open };
    std::uint32_t id = 0;
    tcp::socket socket;
    steady_timer timer;
    State state = State::Opening;
    std::string rule_id;
    std::string remote_host;
    std::uint16_t remote_port = 0;
    std::uint32_t send_window = pf::kInitialWindow;
    // Credit still available to the peer for DATA on this channel. DATA that
    // exceeds it is a peer flow-control violation, never queued.
    std::uint32_t recv_window = pf::kInitialWindow;
    std::uint32_t recv_unacked = 0;
    bool read_in_progress = false;
    bool read_paused = false;
    bool fin_sent = false;
    bool fin_received = false;
    bool fin_applied = false;
    bool write_in_progress = false;
    bool closed = false;
    bool reset_sent = false;
    std::deque<std::string> write_queue;
    std::vector<std::uint8_t> read_buffer;
  };

  struct Listener {
    explicit Listener(asio::io_context& io) : acceptor(io) {}
    std::string rule_id;
    tcp::acceptor acceptor;
    bool active = false;
  };

  struct InternalStatus {
    PortForwardRuleStatus::State state = PortForwardRuleStatus::State::Starting;
    std::string error;
    int active = 0;
    std::uint64_t total = 0;
  };

  void Run() {
    try {
      io_.run();
    } catch (...) {
    }
  }

  bool Send(pf::FrameType type, std::uint32_t channel,
            std::vector<std::uint8_t> payload = {}) {
    pf::Frame frame{type, channel, std::move(payload)};
    std::vector<std::uint8_t> bytes;
    if (!pf::EncodeFrame(frame, &bytes)) return false;
    if (!send_) return false;
    try {
      return send_(bytes.data(), bytes.size());
    } catch (...) {
      return false;
    }
  }

  bool SendCode(pf::FrameType type, std::uint32_t channel,
                const std::string& code) {
    const std::string safe = pf::ValidResetCode(code) ? code : "remote_error";
    return Send(type, channel,
                std::vector<std::uint8_t>(safe.begin(), safe.end()));
  }

  static std::string PayloadCode(const std::vector<std::uint8_t>& payload) {
    std::string code(reinterpret_cast<const char*>(payload.data()),
                     payload.size());
    return pf::ValidResetCode(code) ? code : "remote_rejected";
  }

  void PublishStatus() {
    if (role_ != Role::Controller) return;
    std::vector<PortForwardRuleStatus> snapshot;
    snapshot.reserve(rules_.size());
    for (const auto& rule : rules_) {
      PortForwardRuleStatus status;
      status.rule_id = rule.id;
      const auto found = internal_.find(rule.id);
      if (found == internal_.end()) {
        status.state = PortForwardRuleStatus::State::Starting;
      } else {
        status.state = found->second.state;
        status.error = found->second.error;
        status.active_connections = found->second.active;
        status.total_connections = found->second.total;
      }
      snapshot.push_back(std::move(status));
    }
    std::lock_guard lock(status_mutex_);
    statuses_ = std::move(snapshot);
  }

  void NoteRuleError(const std::string& rule_id, const std::string& code) {
    if (rule_id.empty()) return;
    auto& status = internal_[rule_id];
    status.error = code;
  }

  void StartRule(const PortForwardRule& rule) {
    auto listener = std::make_shared<Listener>(io_);
    listener->rule_id = rule.id;
    asio::error_code error;
    listener->acceptor.open(tcp::v4(), error);
#ifdef _WIN32
    // Windows SO_REUSEADDR permits another socket to bind the same port.
    // Require an exclusive loopback listener like the LAN transport does.
    if (!error)
      listener->acceptor.set_option(asio::socket_base::reuse_address(false),
                                    error);
    if (!error) {
      const BOOL exclusive = TRUE;
      if (::setsockopt(listener->acceptor.native_handle(), SOL_SOCKET,
                       SO_EXCLUSIVEADDRUSE,
                       reinterpret_cast<const char*>(&exclusive),
                       sizeof(exclusive)) == SOCKET_ERROR)
        error = asio::error_code(WSAGetLastError(),
                                 asio::error::get_system_category());
    }
#else
    if (!error)
      listener->acceptor.set_option(asio::socket_base::reuse_address(true),
                                    error);
#endif
    if (!error)
      listener->acceptor.bind(
          tcp::endpoint(asio::ip::address_v4::loopback(), rule.local_port),
          error);
    if (!error)
      listener->acceptor.listen(asio::socket_base::max_listen_connections,
                                error);
    if (error) {
      const bool in_use = error == asio::error::address_in_use ||
                          error == asio::error::access_denied;
      auto& status = internal_[rule.id];
      status.state = PortForwardRuleStatus::State::Error;
      status.error = in_use ? "local_port_in_use" : "listen_failed";
      status.active = 0;
      PublishStatus();
      asio::error_code ignored;
      listener->acceptor.close(ignored);
      return;
    }
    listener->active = true;
    listeners_[rule.id] = listener;
    auto& status = internal_[rule.id];
    status.state = PortForwardRuleStatus::State::Listening;
    status.error.clear();
    status.active = 0;
    StartAccept(listener);
    PublishStatus();
  }

  void CloseListener(const std::string& rule_id) {
    const auto found = listeners_.find(rule_id);
    if (found == listeners_.end()) return;
    found->second->active = false;
    asio::error_code ignored;
    found->second->acceptor.cancel(ignored);
    found->second->acceptor.close(ignored);
    listeners_.erase(found);
  }

  void StartAccept(const std::shared_ptr<Listener>& listener) {
    auto weak = weak_from_this();
    listener->acceptor.async_accept(
        [weak, listener](const asio::error_code& error, tcp::socket socket) {
          auto self = weak.lock();
          if (!self) return;
          if (!listener->active) return;
          const auto current = self->listeners_.find(listener->rule_id);
          if (current == self->listeners_.end() || current->second != listener)
            return;
          if (error) {
            if (error == asio::error::operation_aborted) return;
            auto retry = std::make_shared<steady_timer>(self->io_);
            retry->expires_after(std::chrono::milliseconds(100));
            retry->async_wait([weak, listener, retry](
                                  const asio::error_code& wait_error) {
              auto self = weak.lock();
              if (!self || wait_error) return;
              if (!listener->active) return;
              const auto current =
                  self->listeners_.find(listener->rule_id);
              if (current == self->listeners_.end() ||
                  current->second != listener)
                return;
              self->StartAccept(listener);
            });
            return;
          }
          self->StartAccept(listener);
          self->OnAccepted(listener, std::move(socket));
        });
  }

  std::uint32_t NextChannelId() {
    for (std::uint32_t attempts = 0; attempts < 100000; ++attempts) {
      const std::uint32_t id = next_channel_id_++;
      if (next_channel_id_ == 0) next_channel_id_ = 1;
      if (id != 0 && channels_.count(id) == 0) return id;
    }
    return 0;
  }

  void OnAccepted(const std::shared_ptr<Listener>& listener, tcp::socket socket) {
    const auto rule_it = std::find_if(
        rules_.begin(), rules_.end(),
        [&listener](const PortForwardRule& rule) {
          return rule.id == listener->rule_id;
        });
    if (rule_it == rules_.end() || !rule_it->enabled) return;
    if (!socket.is_open()) return;
    if (channels_.size() >= kMaxChannels) {
      asio::error_code ignored;
      socket.close(ignored);
      return;
    }
    const auto id = NextChannelId();
    if (id == 0) {
      asio::error_code ignored;
      socket.close(ignored);
      return;
    }
    asio::error_code option_error;
    socket.set_option(tcp::no_delay(true), option_error);
    auto channel = std::make_shared<Channel>(io_);
    channel->id = id;
    channel->socket = std::move(socket);
    channel->state = Channel::State::Opening;
    channel->rule_id = rule_it->id;
    channel->remote_host = rule_it->remote_host;
    channel->remote_port = rule_it->remote_port;
    channels_[id] = channel;
    auto& status = internal_[rule_it->id];
    if (status.state != PortForwardRuleStatus::State::Listening) {
      status.state = PortForwardRuleStatus::State::Listening;
    }
    ++status.active;
    ++status.total;

    std::vector<std::uint8_t> open_payload;
    if (!pf::EncodeOpenPayload(rule_it->remote_port, rule_it->remote_host,
                               &open_payload)) {
      CloseChannel(channel, false);
      return;
    }
    PublishStatus();
    if (!Send(pf::FrameType::Open, id, std::move(open_payload))) {
      CloseChannel(channel, false);
      return;
    }
    ArmOpenTimer(channel);
  }

  void ArmOpenTimer(const std::shared_ptr<Channel>& channel) {
    auto weak = weak_from_this();
    std::weak_ptr<Channel> weak_channel = channel;
    channel->timer.expires_after(std::chrono::milliseconds(pf::kOpenTimeoutMs));
    channel->timer.async_wait([weak, weak_channel](const asio::error_code& error) {
      if (error) return;
      auto self = weak.lock();
      auto channel = weak_channel.lock();
      if (!self || !channel || channel->closed) return;
      if (channel->state != Channel::State::Opening) return;
      self->NoteRuleError(channel->rule_id, "remote_timeout");
      self->CloseChannel(channel, true, "open_timeout");
    });
  }

  void StartRead(const std::shared_ptr<Channel>& channel) {
    if (!channel || channel->closed || channel->fin_sent ||
        channel->state != Channel::State::Open || channel->read_in_progress)
      return;
    if (channel->send_window == 0) {
      channel->read_paused = true;
      return;
    }
    channel->read_paused = false;
    channel->read_in_progress = true;
    const std::size_t want = std::min<std::size_t>(
        pf::kMaxDataPayload, channel->send_window);
    channel->read_buffer.resize(want);
    auto weak = weak_from_this();
    std::weak_ptr<Channel> weak_channel = channel;
    channel->socket.async_read_some(
        asio::buffer(channel->read_buffer.data(), want),
        [weak, weak_channel](const asio::error_code& error, std::size_t size) {
          auto self = weak.lock();
          auto channel = weak_channel.lock();
          if (!self || !channel || channel->closed) return;
          channel->read_in_progress = false;
          if (error) {
            if (error == asio::error::operation_aborted) return;
            if (error == asio::error::eof) self->OnLocalEof(channel);
            else self->CloseChannel(channel, true, "read_failed");
            return;
          }
          if (size == 0) {
            self->OnLocalEof(channel);
            return;
          }
          if (size > channel->send_window) {
            self->CloseChannel(channel, true, "flow_control_error");
            return;
          }
          channel->send_window -= static_cast<std::uint32_t>(size);
          std::vector<std::uint8_t> payload(
              channel->read_buffer.begin(),
              channel->read_buffer.begin() + size);
          if (!self->Send(pf::FrameType::Data, channel->id,
                          std::move(payload))) {
            self->CloseChannel(channel, true, "send_failed");
            return;
          }
          self->StartRead(channel);
        });
  }

  void OnLocalEof(const std::shared_ptr<Channel>& channel) {
    if (!channel || channel->closed || channel->fin_sent) return;
    channel->fin_sent = true;
    if (!Send(pf::FrameType::Fin, channel->id)) {
      CloseChannel(channel, false);
      return;
    }
    MaybeFinish(channel);
  }

  void StartWrite(const std::shared_ptr<Channel>& channel) {
    if (!channel || channel->closed || channel->write_in_progress) return;
    if (channel->write_queue.empty()) {
      if (channel->fin_received && !channel->fin_applied)
        ApplyFinToSocket(channel);
      return;
    }
    channel->write_in_progress = true;
    auto chunk = std::make_shared<std::string>(
        std::move(channel->write_queue.front()));
    channel->write_queue.pop_front();
    auto weak = weak_from_this();
    std::weak_ptr<Channel> weak_channel = channel;
    asio::async_write(channel->socket, asio::buffer(*chunk),
                      [weak, weak_channel, chunk](
                          const asio::error_code& error, std::size_t size) {
                        auto self = weak.lock();
                        auto channel = weak_channel.lock();
                        if (!self || !channel || channel->closed) return;
                        channel->write_in_progress = false;
                        if (error) {
                          if (error == asio::error::operation_aborted) return;
                          self->CloseChannel(channel, true, "write_failed");
                          return;
                        }
                        const auto updated =
                            static_cast<std::uint64_t>(channel->recv_unacked) +
                            size;
                        channel->recv_unacked = static_cast<std::uint32_t>(
                            std::min<std::uint64_t>(updated, UINT32_MAX));
                        const bool drained = channel->write_queue.empty();
                        if (channel->recv_unacked >= pf::kWindowUpdateThreshold ||
                            (drained && channel->recv_unacked > 0 &&
                             (channel->fin_received || channel->fin_sent))) {
                          const auto increment = channel->recv_unacked;
                          channel->recv_unacked = 0;
                          channel->recv_window += increment;
                          std::vector<std::uint8_t> payload;
                          if (pf::EncodeWindowPayload(increment, &payload) &&
                              !self->Send(pf::FrameType::Window, channel->id,
                                          std::move(payload))) {
                            self->CloseChannel(channel, false);
                            return;
                          }
                        }
                        if (!channel->write_queue.empty()) {
                          self->StartWrite(channel);
                        } else if (channel->fin_received &&
                                   !channel->fin_applied) {
                          self->ApplyFinToSocket(channel);
                        }
                      });
  }

  void ApplyFinToSocket(const std::shared_ptr<Channel>& channel) {
    if (!channel || channel->closed || channel->fin_applied) return;
    channel->fin_applied = true;
    asio::error_code ignored;
    if (channel->socket.is_open())
      channel->socket.shutdown(tcp::socket::shutdown_send, ignored);
    MaybeFinish(channel);
  }

  void MaybeFinish(const std::shared_ptr<Channel>& channel) {
    if (!channel || channel->closed) return;
    if (channel->fin_sent && channel->fin_received &&
        channel->write_queue.empty() && !channel->write_in_progress)
      CloseChannel(channel, false);
  }

  void CloseChannel(std::shared_ptr<Channel> channel, bool send_reset,
                    const std::string& code = {}) {
    if (!channel || channel->closed) return;
    channel->closed = true;
    if (send_reset && !channel->reset_sent) {
      channel->reset_sent = true;
      SendCode(pf::FrameType::Reset, channel->id,
               code.empty() ? "reset" : code);
    }
    channel->timer.cancel();
    channel->write_queue.clear();
    asio::error_code ignored;
    if (channel->socket.is_open()) {
      channel->socket.shutdown(tcp::socket::shutdown_both, ignored);
      channel->socket.close(ignored);
    }
    const auto found = channels_.find(channel->id);
    if (found != channels_.end() && found->second == channel)
      channels_.erase(found);
    if (!channel->rule_id.empty()) {
      const auto status = internal_.find(channel->rule_id);
      if (status != internal_.end() && status->second.active > 0)
        --status->second.active;
    }
    PublishStatus();
  }

  void CloseChannelsForRule(const std::string& rule_id,
                            const std::string& code) {
    std::vector<std::shared_ptr<Channel>> victims;
    for (const auto& [id, channel] : channels_) {
      if (channel && channel->rule_id == rule_id) victims.push_back(channel);
    }
    for (const auto& channel : victims) CloseChannel(channel, true, code);
  }

  void HandleOpen(pf::Frame frame) {
    if (role_ != Role::Host) return;
    const std::uint32_t id = frame.channel;
    if (channels_.count(id) != 0) {
      SendCode(pf::FrameType::OpenError, id, "duplicate_channel");
      return;
    }
    if (channels_.size() >= kMaxChannels) {
      SendCode(pf::FrameType::OpenError, id, "too_many_connections");
      return;
    }
    std::uint16_t port = 0;
    std::string host;
    if (!pf::DecodeOpenPayload(frame.payload, &port, &host)) {
      SendCode(pf::FrameType::OpenError, id, "invalid_target");
      return;
    }
    host = NormalizePortForwardRemoteHost(host);
    if (port == 0 || !ValidPortForwardRemoteHost(host) ||
        !IsPortForwardLoopbackHost(host)) {
      SendCode(pf::FrameType::OpenError, id, "invalid_target");
      return;
    }
    // Only loopback destinations on the controlled computer are reachable.
    // Numeric addresses need no DNS lookup; the sole hostname alias is
    // localhost, mapped directly to IPv4 loopback.
    std::string lower = host;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) {
                     return static_cast<char>(std::tolower(c));
                   });
    asio::ip::address address;
    if (lower == "localhost") {
      address = asio::ip::make_address_v4("127.0.0.1");
    } else {
      asio::error_code address_error;
      address = asio::ip::make_address(host, address_error);
      if (address_error) {
        SendCode(pf::FrameType::OpenError, id, "invalid_target");
        return;
      }
    }

    auto channel = std::make_shared<Channel>(io_);
    channel->id = id;
    channel->state = Channel::State::Connecting;
    channel->remote_host = host;
    channel->remote_port = port;
    channels_[id] = channel;

    auto weak = weak_from_this();
    std::weak_ptr<Channel> weak_channel = channel;
    channel->timer.expires_after(std::chrono::milliseconds(pf::kOpenTimeoutMs));
    channel->timer.async_wait([weak, weak_channel](const asio::error_code& error) {
      if (error) return;
      auto self = weak.lock();
      auto channel = weak_channel.lock();
      if (!self || !channel || channel->closed) return;
      if (channel->state != Channel::State::Connecting) return;
      self->SendCode(pf::FrameType::OpenError, channel->id, "connect_timeout");
      self->CloseChannel(channel, false);
    });

    std::array<tcp::endpoint, 1> endpoints{
        tcp::endpoint(address, port)};
    asio::async_connect(
        channel->socket, endpoints,
        [weak, weak_channel](const asio::error_code& connect_error,
                             const tcp::endpoint&) {
          auto self = weak.lock();
          auto channel = weak_channel.lock();
          if (!self || !channel || channel->closed) return;
          if (channel->state != Channel::State::Connecting) return;
          if (connect_error) {
            if (connect_error == asio::error::operation_aborted) return;
            self->SendCode(pf::FrameType::OpenError, channel->id,
                           "connect_failed");
            self->CloseChannel(channel, false);
            return;
          }
          asio::error_code option_error;
          channel->socket.set_option(tcp::no_delay(true), option_error);
          channel->state = Channel::State::Open;
          channel->timer.cancel();
          if (!self->Send(pf::FrameType::OpenOk, channel->id)) {
            self->CloseChannel(channel, false);
            return;
          }
          self->StartRead(channel);
        });
  }

  void HandleOpenOk(std::uint32_t id) {
    if (role_ != Role::Controller) return;
    const auto found = channels_.find(id);
    if (found == channels_.end()) {
      SendCode(pf::FrameType::Reset, id, "unknown_channel");
      return;
    }
    const auto channel = found->second;
    if (channel->state != Channel::State::Opening) {
      CloseChannel(channel, true, "protocol_error");
      return;
    }
    channel->state = Channel::State::Open;
    channel->timer.cancel();
    if (!channel->rule_id.empty()) {
      const auto status = internal_.find(channel->rule_id);
      if (status != internal_.end() &&
          status->second.state == PortForwardRuleStatus::State::Listening)
        status->second.error.clear();
    }
    PublishStatus();
    StartRead(channel);
  }

  void HandleOpenError(std::uint32_t id, const std::string& code) {
    if (role_ != Role::Controller) return;
    const auto found = channels_.find(id);
    if (found == channels_.end()) return;
    const auto channel = found->second;
    if (channel->state != Channel::State::Opening) return;
    NoteRuleError(channel->rule_id, code);
    CloseChannel(channel, false);
  }

  void HandleData(std::uint32_t id, std::vector<std::uint8_t> payload) {
    const auto found = channels_.find(id);
    if (found == channels_.end()) {
      SendCode(pf::FrameType::Reset, id, "unknown_channel");
      return;
    }
    const auto channel = found->second;
    if (channel->state != Channel::State::Open || channel->fin_received ||
        channel->closed) {
      CloseChannel(channel, true, "protocol_error");
      return;
    }
    if (payload.empty() || payload.size() > channel->recv_window) {
      CloseChannel(channel, true, "flow_control_error");
      return;
    }
    channel->recv_window -= static_cast<std::uint32_t>(payload.size());
    channel->write_queue.emplace_back(
        reinterpret_cast<const char*>(payload.data()), payload.size());
    StartWrite(channel);
  }

  void HandleWindow(std::uint32_t id,
                    const std::vector<std::uint8_t>& payload) {
    std::uint32_t increment = 0;
    if (!pf::DecodeWindowPayload(payload, &increment)) return;
    const auto found = channels_.find(id);
    if (found == channels_.end()) return;
    const auto channel = found->second;
    if (channel->state != Channel::State::Open || channel->closed) return;
    const auto updated =
        static_cast<std::uint64_t>(channel->send_window) + increment;
    if (updated > pf::kMaxWindow) {
      CloseChannel(channel, true, "flow_control_error");
      return;
    }
    channel->send_window = static_cast<std::uint32_t>(updated);
    if (channel->read_paused && channel->send_window > 0) {
      channel->read_paused = false;
      StartRead(channel);
    }
  }

  void HandleFin(std::uint32_t id) {
    const auto found = channels_.find(id);
    if (found == channels_.end()) return;
    const auto channel = found->second;
    if (channel->state != Channel::State::Open) {
      CloseChannel(channel, true, "protocol_error");
      return;
    }
    if (channel->fin_received) return;
    channel->fin_received = true;
    if (!channel->write_in_progress && channel->write_queue.empty())
      ApplyFinToSocket(channel);
    MaybeFinish(channel);
  }

  void HandleReset(std::uint32_t id) {
    const auto found = channels_.find(id);
    if (found == channels_.end()) return;
    // Keep the channel alive across the map erase performed by CloseChannel.
    auto channel = found->second;
    CloseChannel(std::move(channel), false);
  }

  void ShutdownOnIo() {
    if (stopped_.load()) return;
    stopping_.store(true);
    for (auto& [id, listener] : listeners_) {
      if (!listener) continue;
      listener->active = false;
      asio::error_code ignored;
      listener->acceptor.cancel(ignored);
      listener->acceptor.close(ignored);
    }
    listeners_.clear();
    std::vector<std::shared_ptr<Channel>> victims;
    victims.reserve(channels_.size());
    for (auto& [id, channel] : channels_)
      if (channel) victims.push_back(channel);
    channels_.clear();
    for (const auto& channel : victims) {
      channel->closed = true;
      channel->timer.cancel();
      asio::error_code ignored;
      if (channel->socket.is_open()) {
        channel->socket.shutdown(tcp::socket::shutdown_both, ignored);
        channel->socket.close(ignored);
      }
      channel->write_queue.clear();
    }
    {
      std::lock_guard lock(status_mutex_);
      statuses_.clear();
    }
    stopped_.store(true);
    work_.reset();
  }

  Role role_;
  SendFn send_;
  asio::io_context io_;
  asio::executor_work_guard<asio::io_context::executor_type> work_;
  std::thread thread_;
  std::atomic<bool> stopping_{false};
  std::atomic<bool> stopped_{false};
  std::uint32_t next_channel_id_ = 1;
  std::vector<PortForwardRule> rules_;
  std::unordered_map<std::string, InternalStatus> internal_;
  std::unordered_map<std::string, std::string> last_attempt_;
  std::unordered_map<std::uint32_t, std::shared_ptr<Channel>> channels_;
  std::unordered_map<std::string, std::shared_ptr<Listener>> listeners_;
  mutable std::mutex status_mutex_;
  std::vector<PortForwardRuleStatus> statuses_;
};

PortForwardEngine::PortForwardEngine(Role role, SendFn send)
    : impl_(std::make_shared<Impl>(role, std::move(send))) {
  impl_->Start();
}

PortForwardEngine::~PortForwardEngine() { Shutdown(); }

void PortForwardEngine::SetRules(const std::vector<PortForwardRule>& rules) {
  impl_->Post([rules](Impl& self) { self.ApplyRules(rules); });
}

void PortForwardEngine::Receive(const std::uint8_t* data, std::size_t size) {
  pf::Frame frame;
  if (!pf::DecodeFrame(data, size, &frame)) return;
  if (impl_->Stopping()) return;
  impl_->Post([frame = std::move(frame)](Impl& self) mutable {
    self.HandleFrame(std::move(frame));
  });
}

std::vector<PortForwardRuleStatus> PortForwardEngine::Statuses() const {
  return impl_->StatusesSnapshot();
}

void PortForwardEngine::Shutdown() {
  if (!impl_) return;
  impl_->RequestStop();
  impl_->Join();
}

}  // namespace crossdesk
