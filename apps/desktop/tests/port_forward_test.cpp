// Port mapping protocol, rule store and end-to-end tunnel tests.
// Uses only standalone Asio sockets so it runs without the desktop UI.

#include <asio.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "features/port_forward/port_forward_engine.h"
#include "features/port_forward/port_forward_protocol.h"
#include "features/port_forward/port_forward_rule.h"
#include "features/port_forward/port_forward_store.h"

namespace {
using asio::ip::tcp;
namespace pf = crossdesk::port_forward;

int g_failures = 0;

void Check(bool condition, const char* message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << "\n";
    ++g_failures;
  }
}

template <typename Predicate>
bool WaitFor(Predicate&& predicate, int timeout_ms = 6000) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return predicate();
}

std::uint16_t ReserveEphemeralPort(asio::io_context& io) {
  tcp::acceptor acceptor(io);
  asio::error_code error;
  acceptor.open(tcp::v4(), error);
  acceptor.set_option(asio::socket_base::reuse_address(true), error);
  acceptor.bind(tcp::endpoint(asio::ip::address_v4::loopback(), 0), error);
  const auto port = acceptor.local_endpoint(error).port();
  acceptor.close(error);
  return port;
}

class EchoServer {
 public:
  EchoServer() : acceptor_(io_) {
    asio::error_code error;
    acceptor_.open(tcp::v4(), error);
    acceptor_.set_option(asio::socket_base::reuse_address(true), error);
    acceptor_.bind(tcp::endpoint(asio::ip::address_v4::loopback(), 0), error);
    acceptor_.listen(asio::socket_base::max_listen_connections, error);
    port_ = acceptor_.local_endpoint(error).port();
    thread_ = std::thread([this] { AcceptLoop(); });
  }

  ~EchoServer() { Stop(); }

  std::uint16_t port() const { return port_; }

  void Stop() {
    if (stopped_.exchange(true)) return;
    // Wake the blocking accept() so the accept loop observes stopped_.
    {
      asio::error_code ignored;
      tcp::socket wake(io_);
      wake.connect(tcp::endpoint(asio::ip::address_v4::loopback(), port_),
                   ignored);
    }
    if (thread_.joinable()) thread_.join();
    asio::error_code ignored;
    acceptor_.close(ignored);
    std::lock_guard lock(mutex_);
    for (auto& worker : workers_) {
      if (worker.joinable()) worker.join();
    }
    workers_.clear();
  }

 private:
  void AcceptLoop() {
    while (!stopped_.load()) {
      tcp::socket socket(io_);
      asio::error_code error;
      acceptor_.accept(socket, error);
      if (error) break;
      std::lock_guard lock(mutex_);
      workers_.emplace_back([this, socket = std::move(socket)]() mutable {
        char buffer[16384];
        while (!stopped_.load()) {
          asio::error_code read_error;
          const auto size =
              socket.read_some(asio::buffer(buffer), read_error);
          if (read_error) break;
          asio::error_code write_error;
          asio::write(socket, asio::buffer(buffer, size), write_error);
          if (write_error) break;
        }
        asio::error_code ignored;
        socket.shutdown(tcp::socket::shutdown_both, ignored);
        socket.close(ignored);
      });
    }
  }

  asio::io_context io_;
  tcp::acceptor acceptor_;
  std::uint16_t port_ = 0;
  std::atomic<bool> stopped_{false};
  std::thread thread_;
  std::mutex mutex_;
  std::vector<std::thread> workers_;
};

void TestProtocol() {
  pf::Frame open;
  open.type = pf::FrameType::Open;
  open.channel = 7;
  Check(pf::EncodeOpenPayload(8080, "example.local", &open.payload),
        "ENCODE OPEN");
  std::vector<std::uint8_t> wire;
  Check(pf::EncodeFrame(open, &wire), "ENCODE OPEN FRAME");
  Check(wire.size() == pf::kFrameHeaderSize + open.payload.size(),
        "OPEN FRAME SIZE");
  pf::Frame decoded;
  Check(pf::DecodeFrame(wire.data(), wire.size(), &decoded),
        "DECODE OPEN FRAME");
  std::uint16_t port = 0;
  std::string host;
  Check(decoded.type == pf::FrameType::Open && decoded.channel == 7 &&
            pf::DecodeOpenPayload(decoded.payload, &port, &host),
        "DECODE OPEN PAYLOAD");
  Check(port == 8080 && host == "example.local", "OPEN ROUNDTRIP");

  pf::Frame data;
  data.type = pf::FrameType::Data;
  data.channel = 42;
  data.payload.assign(pf::kMaxDataPayload, 0x5A);
  Check(pf::EncodeFrame(data, &wire), "ENCODE MAX DATA");
  Check(pf::DecodeFrame(wire.data(), wire.size(), &decoded) &&
            decoded.type == pf::FrameType::Data &&
            decoded.payload.size() == pf::kMaxDataPayload,
        "DECODE MAX DATA");

  data.payload.push_back(1);
  Check(!pf::EncodeFrame(data, &wire), "REJECT OVERSIZED DATA");

  Check(pf::EncodeFrame(open, &wire), "REENCODE OPEN");
  wire[0] ^= 0xFF;
  Check(!pf::DecodeFrame(wire.data(), wire.size(), &decoded),
        "REJECT BAD MAGIC");
  Check(pf::EncodeFrame(open, &wire), "REENCODE OPEN 2");
  wire[4] = 2;
  Check(!pf::DecodeFrame(wire.data(), wire.size(), &decoded),
        "REJECT BAD VERSION");
  Check(pf::EncodeFrame(open, &wire), "REENCODE OPEN 3");
  wire.pop_back();
  Check(!pf::DecodeFrame(wire.data(), wire.size(), &decoded),
        "REJECT TRUNCATED FRAME");
  Check(!pf::DecodeFrame(wire.data(), pf::kFrameHeaderSize - 1, &decoded),
        "REJECT SHORT FRAME");

  pf::Frame empty_data;
  empty_data.type = pf::FrameType::Data;
  empty_data.channel = 1;
  Check(!pf::EncodeFrame(empty_data, &wire), "REJECT EMPTY DATA");

  pf::Frame zero_channel;
  zero_channel.type = pf::FrameType::Fin;
  zero_channel.channel = 0;
  Check(!pf::EncodeFrame(zero_channel, &wire), "REJECT ZERO CHANNEL");

  std::vector<std::uint8_t> window;
  Check(pf::EncodeWindowPayload(4096, &window), "ENCODE WINDOW");
  std::uint32_t increment = 0;
  Check(pf::DecodeWindowPayload(window, &increment) && increment == 4096,
        "DECODE WINDOW");
  Check(!pf::EncodeWindowPayload(0, &window), "REJECT ZERO WINDOW");
  Check(!pf::EncodeWindowPayload(pf::kMaxWindow + 1, &window),
        "REJECT HUGE WINDOW");

  pf::Frame bad_open;
  bad_open.type = pf::FrameType::Open;
  bad_open.channel = 1;
  bad_open.payload = {0, 1, 0, 2, 'a'};
  Check(!pf::DecodeFrame((pf::EncodeFrame(bad_open, &wire), wire.data()),
                         wire.size(), &decoded),
        "REJECT BAD OPEN LENGTH");
}

void TestRulesAndStore() {
  using crossdesk::PortForwardRule;
  crossdesk::PortForwardRule rule;
  rule.id = crossdesk::NewPortForwardRuleId();
  rule.name = "  Local web  ";
  rule.local_port = 18080;
  rule.remote_host = " [::1] ";
  rule.remote_port = 8080;
  const auto normalized = crossdesk::NormalizePortForwardRemoteHost(rule.remote_host);
  rule.remote_host = normalized;
  rule.name = crossdesk::TrimPortForwardText(rule.name);
  Check(rule.id.size() == 32, "RULE ID LENGTH");
  Check(crossdesk::ValidatePortForwardRule(rule).empty(), "RULE VALID");
  Check(rule.remote_host == "::1", "STRIP IPV6 BRACKETS");
  Check(crossdesk::ValidPortForwardRemoteHost("host.lan") &&
            crossdesk::ValidPortForwardRemoteHost("10.0.0.5") &&
            !crossdesk::ValidPortForwardRemoteHost("bad host") &&
            !crossdesk::ValidPortForwardRemoteHost("http://x") &&
            !crossdesk::ValidPortForwardRemoteHost(""),
        "HOST VALIDATION");
  Check(crossdesk::IsPortForwardLoopbackHost("127.0.0.1") &&
            crossdesk::IsPortForwardLoopbackHost("127.1.2.3") &&
            crossdesk::IsPortForwardLoopbackHost("::1") &&
            crossdesk::IsPortForwardLoopbackHost("localhost") &&
            crossdesk::IsPortForwardLoopbackHost("LOCALHOST") &&
            !crossdesk::IsPortForwardLoopbackHost("192.168.1.10") &&
            !crossdesk::IsPortForwardLoopbackHost("0.0.0.0") &&
            !crossdesk::IsPortForwardLoopbackHost("::") &&
            !crossdesk::IsPortForwardLoopbackHost("example.com"),
        "LOOPBACK HOST POLICY");

  auto json = crossdesk::PortForwardRuleToJson(rule);
  PortForwardRule parsed;
  Check(crossdesk::PortForwardRuleFromJson(json, &parsed) &&
            parsed.id == rule.id && parsed.name == "Local web" &&
            parsed.local_port == 18080 && parsed.remote_host == "::1" &&
            parsed.remote_port == 8080 && parsed.enabled,
        "RULE JSON ROUNDTRIP");

  PortForwardRule bad = rule;
  bad.local_port = 0;
  Check(!crossdesk::ValidatePortForwardRule(bad).empty(), "REJECT PORT ZERO");
  bad = rule;
  bad.remote_host = "not a host";
  Check(!crossdesk::ValidatePortForwardRule(bad).empty(),
        "REJECT BAD HOST");
  bad = rule;
  bad.name.assign(100, 'a');
  Check(!crossdesk::ValidatePortForwardRule(bad).empty(), "REJECT LONG NAME");

  const auto root =
      std::filesystem::temp_directory_path() /
      ("crossdesk-port-forward-test-" +
       crossdesk::NewPortForwardRuleId());
  std::filesystem::create_directories(root);
  const auto path = root / "port_forward.json";
  crossdesk::PortForwardStore store;
  Check(store.Load(path), "LOAD MISSING STORE");
  Check(store.Rules("device-a").empty(), "MISSING STORE EMPTY");
  Check(store.SaveRules("device-a", {rule}), "SAVE RULES");
  crossdesk::PortForwardStore reloaded;
  Check(reloaded.Load(path), "RELOAD STORE");
  const auto rules = reloaded.Rules("device-a");
  Check(rules.size() == 1 && rules[0].id == rule.id &&
            rules[0].local_port == 18080 && rules[0].name == "Local web",
        "RELOADED RULES MATCH");
  PortForwardRule duplicate = rule;
  duplicate.id = crossdesk::NewPortForwardRuleId();
  Check(!reloaded.SaveRules("device-a", {rule, duplicate}),
        "REJECT DUPLICATE LOCAL PORT");
  Check(reloaded.Rules("device-a").size() == 1,
        "FAILED SAVE KEEPS STATE");
  {
    std::ofstream broken(path, std::ios::binary | std::ios::trunc);
    broken << "{ not json";
  }
  crossdesk::PortForwardStore broken_store;
  Check(!broken_store.Load(path), "REJECT MALFORMED STORE");
  Check(broken_store.Rules("device-a").empty(),
        "MALFORMED STORE EMPTY");
  std::error_code ignored;
  std::filesystem::remove_all(root, ignored);
}

const crossdesk::PortForwardRuleStatus* FindStatus(
    const std::vector<crossdesk::PortForwardRuleStatus>& statuses,
    const std::string& id, crossdesk::PortForwardRuleStatus* out) {
  for (const auto& status : statuses) {
    if (status.rule_id == id) {
      *out = status;
      return out;
    }
  }
  return nullptr;
}

void TestEngine() {
  using crossdesk::PortForwardEngine;
  using crossdesk::PortForwardRule;
  using crossdesk::PortForwardRuleStatus;
  asio::io_context client_io;
  EchoServer echo;

  std::mutex engines_mutex;
  std::shared_ptr<PortForwardEngine> controller;
  std::shared_ptr<PortForwardEngine> host;
  auto send_to_host = [&](const std::uint8_t* data,
                          std::size_t size) -> bool {
    std::shared_ptr<PortForwardEngine> target;
    {
      std::lock_guard lock(engines_mutex);
      target = host;
    }
    if (!target) return false;
    target->Receive(data, size);
    return true;
  };
  auto send_to_controller = [&](const std::uint8_t* data,
                                std::size_t size) -> bool {
    std::shared_ptr<PortForwardEngine> target;
    {
      std::lock_guard lock(engines_mutex);
      target = controller;
    }
    if (!target) return false;
    target->Receive(data, size);
    return true;
  };
  host = std::make_shared<PortForwardEngine>(
      PortForwardEngine::Role::Host, send_to_controller);
  controller = std::make_shared<PortForwardEngine>(
      PortForwardEngine::Role::Controller, send_to_host);

  const auto local_port = ReserveEphemeralPort(client_io);
  PortForwardRule rule;
  rule.id = "rule-one";
  rule.name = "echo";
  rule.local_port = local_port;
  rule.remote_host = "127.0.0.1";
  rule.remote_port = echo.port();
  rule.enabled = true;

  auto status_of = [&](const std::string& id) {
    PortForwardRuleStatus status;
    if (!FindStatus(controller->Statuses(), id, &status)) return status;
    return status;
  };

  controller->SetRules({rule});
  Check(WaitFor([&] {
          return status_of(rule.id).state ==
                 PortForwardRuleStatus::State::Listening;
        }),
        "RULE LISTENING");

  // A large transfer crosses the credit window multiple times and checks that
  // half-closing the local write side still delivers the echo and EOF.
  {
    tcp::socket client(client_io);
    client.connect(tcp::endpoint(asio::ip::address_v4::loopback(), local_port));
    Check(client.is_open(), "CLIENT CONNECTED");
    constexpr std::size_t kTotal = 700 * 1024;
    std::string sent;
    sent.resize(kTotal);
    for (std::size_t i = 0; i < kTotal; ++i)
      sent[i] = static_cast<char>((i * 31) & 0xFF);
    std::string received;
    received.reserve(kTotal);
    std::thread reader([&] {
      char buffer[8192];
      asio::error_code error;
      while (true) {
        const auto size = client.read_some(asio::buffer(buffer), error);
        if (size > 0) received.append(buffer, size);
        if (error) break;
      }
      Check(error == asio::error::eof, "ECHO STREAM EOF");
    });
    asio::error_code write_error;
    asio::write(client, asio::buffer(sent), write_error);
    Check(!write_error, "CLIENT WRITE LARGE");
    client.shutdown(tcp::socket::shutdown_send, write_error);
    reader.join();
    Check(received.size() == kTotal, "ECHO LARGE LENGTH");
    Check(received == sent, "ECHO LARGE CONTENT");
    Check(WaitFor([&] { return status_of(rule.id).active_connections == 0; }),
          "CHANNEL CLOSED AFTER HALF CLOSE");
    Check(status_of(rule.id).total_connections == 1,
          "TOTAL CONNECTION COUNT");
  }

  // Multiple simultaneous connections stay isolated.
  {
    constexpr int kClients = 3;
    std::vector<std::thread> threads;
    std::atomic<int> failures{0};
    for (int index = 0; index < kClients; ++index) {
      threads.emplace_back([&, index] {
        tcp::socket client(client_io);
        asio::error_code error;
        client.connect(tcp::endpoint(asio::ip::address_v4::loopback(),
                                     local_port),
                      error);
        if (error) {
          ++failures;
          return;
        }
        std::string sent(4096 + index * 90000,
                         static_cast<char>('A' + index));
        std::string received;
        std::thread reader([&] {
          char buffer[4096];
          while (true) {
            asio::error_code read_error;
            const auto size = client.read_some(asio::buffer(buffer), read_error);
            if (size > 0) received.append(buffer, size);
            if (read_error) break;
          }
        });
        asio::write(client, asio::buffer(sent), error);
        client.shutdown(tcp::socket::shutdown_send, error);
        reader.join();
        if (received != sent) ++failures;
      });
    }
    for (auto& thread : threads) thread.join();
    Check(failures.load() == 0, "CONCURRENT ECHO CLIENTS");
    Check(WaitFor([&] { return status_of(rule.id).active_connections == 0; }),
          "CONCURRENT CHANNELS CLOSED");
    Check(status_of(rule.id).total_connections == 4,
          "TOTAL CONNECTION COUNT AFTER CONCURRENT");
  }

  // A target that refuses connections reports its error on the rule.
  {
    const auto failed_port = ReserveEphemeralPort(client_io);
    const auto unreachable_target = ReserveEphemeralPort(client_io);
    PortForwardRule failing;
    failing.id = "rule-fail";
    failing.name = "closed";
    failing.local_port = failed_port;
    failing.remote_host = "127.0.0.1";
    failing.remote_port = unreachable_target;
    failing.enabled = true;
    controller->SetRules({rule, failing});
    Check(WaitFor([&] {
            return status_of(failing.id).state ==
                   PortForwardRuleStatus::State::Listening;
          }),
          "SECOND RULE LISTENING");
    tcp::socket client(client_io);
    client.connect(tcp::endpoint(asio::ip::address_v4::loopback(), failed_port));
    Check(WaitFor([&] {
            const auto status = status_of(failing.id);
            return status.active_connections == 0 && !status.error.empty();
          }),
          "REMOTE CONNECT FAILURE REPORTED");
    Check(status_of(failing.id).error == "connect_failed",
          "REMOTE CONNECT FAILURE CODE");
    client.close();
  }

  // The host relay enforces loopback targets even when a rule bypasses the
  // controller's validation and names an arbitrary LAN or public address.
  {
    const auto nonloopback_port = ReserveEphemeralPort(client_io);
    PortForwardRule nonloopback;
    nonloopback.id = "rule-nonloopback";
    nonloopback.name = "lan";
    nonloopback.local_port = nonloopback_port;
    nonloopback.remote_host = "192.0.2.10";
    nonloopback.remote_port = 80;
    nonloopback.enabled = true;
    controller->SetRules({rule, nonloopback});
    Check(WaitFor([&] {
            return status_of(nonloopback.id).state ==
                   PortForwardRuleStatus::State::Listening;
          }),
          "NON-LOOPBACK RULE LISTENING");
    tcp::socket client(client_io);
    client.connect(tcp::endpoint(asio::ip::address_v4::loopback(),
                                 nonloopback_port));
    Check(WaitFor([&] {
            const auto status = status_of(nonloopback.id);
            return status.active_connections == 0 &&
                   status.error == "invalid_target";
          }),
          "NON-LOOPBACK TARGET REJECTED BY HOST");
    client.close();
  }

  // A busy local port fails the rule without affecting other rules, and can
  // be retried after the conflict is released.
  {
    const auto busy_port = ReserveEphemeralPort(client_io);
    tcp::acceptor blocker(client_io);
    asio::error_code error;
    blocker.open(tcp::v4(), error);
    blocker.set_option(asio::socket_base::reuse_address(true), error);
    blocker.bind(
        tcp::endpoint(asio::ip::address_v4::loopback(), busy_port), error);
    blocker.listen(asio::socket_base::max_listen_connections, error);
    Check(!error, "BLOCKER BOUND");

    PortForwardRule busy;
    busy.id = "rule-busy";
    busy.local_port = busy_port;
    busy.remote_host = "127.0.0.1";
    busy.remote_port = echo.port();
    busy.enabled = true;
    controller->SetRules({rule, busy});
    Check(WaitFor([&] {
            const auto status = status_of(busy.id);
            return status.state == PortForwardRuleStatus::State::Error &&
                   status.error == "local_port_in_use";
          }),
          "LOCAL PORT CONFLICT REPORTED");
    Check(WaitFor([&] {
            return status_of(rule.id).state ==
                   PortForwardRuleStatus::State::Listening;
          }),
          "OTHER RULE KEEPS LISTENING");
    blocker.close();
    auto enabled = busy;
    enabled.enabled = false;
    controller->SetRules({rule, enabled});
    Check(WaitFor([&] {
            return status_of(busy.id).state ==
                   PortForwardRuleStatus::State::Disabled;
          }),
          "BUSY RULE DISABLED");
    controller->SetRules({rule, busy});
    Check(WaitFor([&] {
            return status_of(busy.id).state ==
                   PortForwardRuleStatus::State::Listening;
          }),
          "LOCAL PORT RETRY LISTENING");
  }

  // Disabling a rule closes both the listener and live connections.
  {
    tcp::socket client(client_io);
    client.connect(tcp::endpoint(asio::ip::address_v4::loopback(), local_port));
    Check(WaitFor([&] { return status_of(rule.id).active_connections == 1; }),
          "ACTIVE CONNECTION BEFORE DISABLE");
    auto disabled = rule;
    disabled.enabled = false;
    controller->SetRules({disabled});
    Check(WaitFor([&] {
            return status_of(rule.id).state ==
                   PortForwardRuleStatus::State::Disabled;
          }),
          "RULE DISABLED");
    Check(WaitFor([&] { return status_of(rule.id).active_connections == 0; }),
          "DISABLED RULE CLOSED CHANNELS");
    asio::error_code error;
    char byte = 0;
    client.read_some(asio::buffer(&byte, 1), error);
    Check(error != asio::error_code(), "DISABLED RULE CLOSES CLIENT");
    tcp::socket rejected(client_io);
    rejected.connect(tcp::endpoint(asio::ip::address_v4::loopback(),
                                   local_port),
                     error);
    Check(error != asio::error_code(), "DISABLED RULE STOPS LISTENING");
    client.close();
  }

  controller->Shutdown();
  host->Shutdown();
  echo.Stop();
}

}  // namespace

int main() {
  TestProtocol();
  TestRulesAndStore();
  TestEngine();
  if (g_failures != 0) {
    std::cerr << g_failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "port forward tests passed\n";
  return 0;
}
