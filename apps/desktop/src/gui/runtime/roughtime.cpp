#include "runtime/roughtime.h"

#include <asio/io_context.hpp>
#include <asio/ip/udp.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <mach/mach_time.h>
#else
#include <time.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "minirtc.h"
#include "network/lan/lan_identity.h"
#include "rd_log.h"

namespace crossdesk {
namespace {
using namespace std::chrono_literals;
using namespace std::string_view_literals;
using asio::ip::udp;

// RFC 10049 v1, UDP 5319. Long-term Ed25519 keys from the operators'
// published server list: github.com/tannerryan/roughtime/blob/main/ecosystem.json
struct Server {
  const char* host;
  std::string_view key;
};
constexpr std::array<Server, 3> kServers{{
    {"time.txryan.com", "iBVjxg/1j7y1+kQUTBYdTabxCppesU/07D4PMDJk2WA="},
    {"rough.time.nl", "v2CievhgKsxzlWPwIkYFUXeA51Akhkv5uhJCj1/kbiY="},
    {"roughtime.gnpk.zip", "nfvS0Ds8q3bSIgwDmnNn+xPUj68K5W4upHuJIJ/QrSM="},
}};

// Include suspend time. A user changing the system date must not move this clock.
int64_t BootMillis() {
#if defined(_WIN32)
  return static_cast<int64_t>(GetTickCount64());
#elif defined(__APPLE__)
  static const auto scale = [] {
    mach_timebase_info_data_t info{};
    mach_timebase_info(&info);
    return double(info.numer) / info.denom / 1000000;
  }();
  return static_cast<int64_t>(mach_continuous_time() * scale);
#else
  timespec ts{};
  if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0) return -1;
  return int64_t(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
#endif
}

const unsigned char* Bytes(std::string_view data) {
  return reinterpret_cast<const unsigned char*>(data.data());
}

uint32_t Read32(std::string_view data) {
  const auto* p = Bytes(data);
  return p[0] | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

uint64_t Read64(std::string_view data) {
  return Read32(data) | uint64_t(Read32(data.substr(4))) << 32;
}

std::string Hash(const std::string& input) {
  unsigned char digest[SHA512_DIGEST_LENGTH];
  if (!SHA512(Bytes(input), input.size(), digest)) return {};
  return {reinterpret_cast<char*>(digest), 32};
}

bool Verify(std::string_view key, std::string_view signature, const std::string& data) {
  if (key.size() != 32 || signature.size() != 64) return false;
  std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> pkey(
      EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, Bytes(key), key.size()), EVP_PKEY_free);
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
  return pkey && ctx &&
         EVP_DigestVerifyInit(ctx.get(), nullptr, nullptr, nullptr, pkey.get()) == 1 &&
         EVP_DigestVerify(ctx.get(), Bytes(signature), signature.size(), Bytes(data), data.size()) == 1;
}

// Tags are sorted as little-endian integers. Offsets are relative to the
// values section, and two equal offsets represent an empty field (e.g. PATH).
using Fields = std::map<std::string_view, std::string_view>;
bool Parse(std::string_view message, Fields& fields) {
  if (message.size() < 8 || message.size() % 4) return false;
  const auto count = Read32(message);
  if (!count || count > message.size() / 8) return false;
  const auto values = message.substr(count * 8);
  size_t offset = 0;
  uint32_t previous = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const auto tag = message.substr((count + i) * 4, 4);
    const size_t end = i + 1 == count ? values.size() : Read32(message.substr((i + 1) * 4));
    if ((i && Read32(tag) <= previous) || end < offset || end > values.size() || end % 4)
      return false;
    fields.emplace(tag, values.substr(offset, end - offset));
    previous = Read32(tag);
    offset = end;
  }
  return true;
}

std::string Request(const std::string& key, const std::string& nonce) {
  std::string packet = "ROUGHTIM";
  const auto append = [&](uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) packet.push_back(char(value >> shift));
  };
  append(1024);
  append(5);
  for (auto offset : {4, 36, 68, 72}) append(offset);
  packet += "VER\0SRV\0NONCTYPEZZZZ"sv;
  append(1);
  packet += Hash("\xff" + key);
  packet += nonce;
  append(0);
  packet.resize(12 + 1024);
  return packet;
}

struct Interval {
  int64_t lower;
  int64_t upper;
};

std::optional<Interval> Validate(const std::string& key, const std::string& nonce,
                                 const std::string& request, std::string_view response) {
  Fields msg, cert, delegation, signed_reply;
  if (response.size() < 12 || response.size() > request.size() ||
      response.substr(0, 8) != "ROUGHTIM" || Read32(response.substr(8)) != response.size() - 12 ||
      !Parse(response.substr(12), msg) || msg["NONC"] != nonce ||
      msg["TYPE"] != "\1\0\0\0"sv || !msg.contains("PATH") ||
      msg["PATH"].size() % 32 || msg["PATH"].size() > 32 * 32 || msg["INDX"].size() != 4 ||
      !Parse(msg["CERT"], cert) || !Parse(cert["DELE"], delegation) ||
      !Parse(msg["SREP"], signed_reply))
    return {};

  using namespace std::string_literals;
  if (!Verify(key, cert["SIG\0"sv], "Roughtime v1 delegation signature\0"s + std::string(cert["DELE"])) ||
      !Verify(delegation["PUBK"], msg["SIG\0"sv],
              "Roughtime v1 response signature\0"s + std::string(msg["SREP"])))
    return {};
  auto versions = signed_reply["VERS"];
  if (signed_reply["VER\0"sv] != "\1\0\0\0"sv || versions.empty() || versions.size() > 128 ||
      signed_reply["RADI"].size() != 4 || signed_reply["MIDP"].size() != 8 ||
      signed_reply["ROOT"].size() != 32 || delegation["MINT"].size() != 8 ||
      delegation["MAXT"].size() != 8)
    return {};
  bool supports_v1 = false;
  for (size_t i = 0; i < versions.size(); i += 4) {
    const auto version = Read32(versions.substr(i));
    if (i && version <= Read32(versions.substr(i - 4))) return {};
    if (version == 1) supports_v1 = true;
  }

  const auto mid = Read64(signed_reply["MIDP"]);
  const auto radius = Read32(signed_reply["RADI"]);
  if (!supports_v1 || radius == 0 || radius > 4 || mid <= radius || mid > 253402300799ULL ||
      mid < Read64(delegation["MINT"]) || mid > Read64(delegation["MAXT"]))
    return {};

  // The Merkle proof binds the signed root to this exact request and nonce.
  auto index = Read32(msg["INDX"]);
  auto hash = Hash('\0' + request);
  for (auto path = msg["PATH"]; !path.empty(); path.remove_prefix(32)) {
    const std::string sibling(path.substr(0, 32));
    hash = Hash('\1' + ((index & 1) ? sibling + hash : hash + sibling));
    index >>= 1;
  }
  if (index || hash != signed_reply["ROOT"]) return {};
  return Interval{int64_t(mid - radius) * 1000, int64_t(mid + radius) * 1000};
}

struct Sample {
  // UTC milliseconds minus the continuous clock, including network delay.
  Interval offset;
  int64_t measured;
};

std::string Exchange(const Server& server, const std::string& request,
                     const std::atomic<bool>& cancelled, int64_t& sent, int64_t& received) {
  // Keep the receive buffer alive until all pending handlers are destroyed.
  std::string response(request.size() + 1, '\0');
  asio::io_context io;
  udp::resolver resolver(io);
  udp::socket socket(io);
  size_t length = 0;
  const auto deadline = std::chrono::steady_clock::now() + 4s;
  resolver.async_resolve(udp::v4(), server.host, "5319",
      [&](asio::error_code error, udp::resolver::results_type addresses) {
        if (error || addresses.empty() || cancelled || std::chrono::steady_clock::now() >= deadline)
          return;
        socket.connect(addresses.begin()->endpoint(), error);
        if (error || cancelled) return;
        sent = BootMillis();
        socket.async_send(asio::buffer(request), [&](asio::error_code ec, size_t bytes) {
          if (ec || bytes != request.size()) return;
          socket.async_receive(asio::buffer(response), [&](asio::error_code ec, size_t bytes) {
            received = BootMillis();
            if (!ec) length = bytes;
          });
        });
      });
  while (!io.stopped() && !cancelled && std::chrono::steady_clock::now() < deadline)
    io.run_for(50ms);
  if (!length) return {};
  response.resize(length);
  return response;
}

std::optional<Sample> Measure(const std::atomic<bool>& cancelled) {
  // RFC 10049 section 8.2: query three independent operators twice in the
  // same randomized order, chaining the entire preceding response.
  auto servers = kServers;
  unsigned char random[32];
  if (cancelled || RAND_bytes(random, sizeof(random)) != 1) return {};
  std::swap(servers[2], servers[random[0] % 3]);
  std::swap(servers[1], servers[random[1] % 2]);
  const auto start = BootMillis();
  std::array<int64_t, 3> lower{}, upper{};
  int64_t previous_lower = 0;
  std::string response;
  for (int round = 0; round < 2; ++round) {
    for (size_t i = 0; i < servers.size(); ++i) {
      const auto& server = servers[i];
      if (cancelled || RAND_bytes(random, sizeof(random)) != 1) return {};
      std::string nonce(reinterpret_cast<char*>(random), sizeof(random));
      if (!response.empty()) nonce = Hash(response + nonce);
      unsigned char decoded[33];
      if (nonce.size() != 32 || server.key.size() != 44 ||
          EVP_DecodeBlock(decoded, Bytes(server.key), 44) != 33)
        return {};
      const std::string key(reinterpret_cast<char*>(decoded), 32);
      const auto request = Request(key, nonce);
      int64_t sent = 0, received = 0;
      response = Exchange(server, request, cancelled, sent, received);
      if (cancelled || start < 0 || sent < start || received < sent ||
          received - sent > 3000 || received - start > 18000)
        return {};
      auto time = Validate(key, nonce, request, response);
      if (!time || previous_lower > time->upper) return {};
      previous_lower = std::max(previous_lower, time->lower);
      const auto lo = time->lower - received;
      const auto hi = time->upper - sent;
      lower[i] = round ? std::max(lower[i], lo) : lo;
      upper[i] = round ? std::min(upper[i], hi) : hi;
    }
  }
  // Require agreement from all operators. Median bounds keep a single
  // unusually narrow or shifted interval from dictating the result.
  std::sort(lower.begin(), lower.end());
  std::sort(upper.begin(), upper.end());
  const auto measured = BootMillis();
  if (lower.back() > upper.front() || measured < start || measured - start > 18000) return {};
  return Sample{{lower[1], upper[1]}, measured};
}

std::mutex clock_mutex;
std::optional<Sample> sample;

bool ReadTime(int64_t* earliest, int64_t* latest) {
  std::lock_guard lock(clock_mutex);
  if (!sample) return false;
  const auto now = BootMillis();
  const auto age = now - sample->measured;
  if (age < 0 || age >= 6 * 60 * 60 * 1000) return false;
  // Budget 100 ppm drift plus clock granularity and round bounds outwards.
  const int64_t margin = 32 + age / 10000;
  *earliest = (now + sample->offset.lower - margin) / 1000;
  *latest = (now + sample->offset.upper + margin + 999) / 1000;
  return true;
}

}  // namespace

Roughtime::~Roughtime() {
  Poll(false);
  // Join before OpenSSL starts process-wide cleanup.
  if (task_.valid()) task_.wait();
}

NetworkTimeStatus Roughtime::Poll(bool enabled) {
  if (enabled != active_) {
    active_ = enabled;
    cancelled_ = true;
    next_ = 0;
    retry_seconds_ = 5;
    std::lock_guard lock(clock_mutex);
    sample.reset();
    MiniRtcSetVerificationClock(enabled ? ReadTime : nullptr);
    lan::SetCertificateClock(enabled ? ReadTime : nullptr);
  }
  if (!enabled) return NetworkTimeStatus::System;
  const auto now = BootMillis();
  const auto retry = [&] {
    LOG_WARN("Roughtime measurement failed, retrying in {} seconds", retry_seconds_);
    next_ = now + 1000 * retry_seconds_;
    retry_seconds_ = std::min(retry_seconds_ * 2, 900);
  };
  if (task_.valid() && task_.wait_for(0s) == std::future_status::ready) {
    const bool success = task_.get();
    if (!cancelled_) {
      if (success) {
        std::lock_guard lock(clock_mutex);
        next_ = sample->measured + 30 * 60 * 1000;
        retry_seconds_ = 5;
      } else {
        retry();
      }
    }
  }
  if (!task_.valid() && now >= next_) {
    cancelled_ = false;
    try {
      task_ = std::async(std::launch::async, [this] {
        try {
          auto result = Measure(cancelled_);
          std::lock_guard lock(clock_mutex);
          if (!result || cancelled_) return false;
          sample = result;
          return true;
        } catch (const std::exception&) {
          return false;
        }
      });
    } catch (const std::system_error&) {
      retry();
    }
  }
  int64_t earliest, latest;
  if (ReadTime(&earliest, &latest)) return NetworkTimeStatus::Ready;
  return task_.valid() ? NetworkTimeStatus::Pending : NetworkTimeStatus::Retry;
}

}  // namespace crossdesk
