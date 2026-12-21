#include "wake_on_lan.h"

#include <asio.hpp>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#endif

#include "lan_identity.h"

namespace crossdesk::wol {
namespace {
using namespace std::chrono_literals;
using Address = asio::ip::address_v4;
std::optional<std::array<uint8_t, 6>> Bytes(const std::string& mac) {
  if (mac.size() != 17) return {};
  std::array<uint8_t, 6> bytes{};
  constexpr std::string_view digits = "0123456789ABCDEF";
  for (size_t i = 0; i < bytes.size(); ++i) {
    const auto high = digits.find(mac[3 * i]), low = digits.find(mac[3 * i + 1]);
    if (high >= 16 || low >= 16 || (i && mac[3 * i - 1] != ':')) return {};
    bytes[i] = static_cast<uint8_t>(high * 16 + low);
  }
  if ((bytes[0] & 1) || bytes == std::array<uint8_t, 6>{}) return {};
  return bytes;
}

#ifdef _WIN32
// NDIS standard adapter keyword. A missing driver setting is unknown, never
// proof that a particular firmware power state can or cannot be woken.
std::optional<bool> MagicEnabled(const char* guid) {
  constexpr auto path =
      R"(SYSTEM\CurrentControlSet\Control\Class\{4d36e972-e325-11ce-bfc1-08002be10318})";
  HKEY key{};
  if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &key) != ERROR_SUCCESS) return {};
  std::optional<bool> result;
  for (DWORD i = 0;; ++i) {
    char name[256], id[64]{}, value[16]{};
    DWORD length = sizeof(name), size = sizeof(id);
    if (RegEnumKeyExA(key, i, name, &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
      break;
    if (RegGetValueA(key, name, "NetCfgInstanceId", RRF_RT_REG_SZ, nullptr, id, &size) ||
        _stricmp(guid, id))
      continue;
    size = sizeof(value);
    if (!RegGetValueA(key, name, "*WakeOnMagicPacket", RRF_RT_REG_SZ, nullptr, value, &size) &&
        (value[0] == '0' || value[0] == '1') && value[1] == 0)
      result = value[0] == '1';
    break;
  }
  RegCloseKey(key);
  return result;
}
#endif
}  // namespace

Diagnostics Inspect() {
  Diagnostics info;
#ifdef _WIN32
  DWORD enabled = 0, size = sizeof(enabled);
  if (!RegGetValueA(HKEY_LOCAL_MACHINE, R"(SYSTEM\CurrentControlSet\Control\Session Manager\Power)",
                    "HiberbootEnabled", RRF_RT_REG_DWORD, nullptr, &enabled, &size))
    info.fast_startup = enabled != 0;
  ULONG length = 16384;
  std::vector<unsigned char> data(length);
  auto* first = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(data.data());
  auto error = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_ALL_INTERFACES, nullptr, first, &length);
  if (error == ERROR_BUFFER_OVERFLOW) {
    data.resize(length);
    first = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(data.data());
    error = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_ALL_INTERFACES, nullptr, first, &length);
  }
  if (error) return info;
  for (auto* a = first; a; a = a->Next) {
    const bool wired = a->IfType == IF_TYPE_ETHERNET_CSMACD;
    if ((!wired && a->IfType != IF_TYPE_IEEE80211) || a->PhysicalAddressLength != 6) continue;
    MIB_IF_ROW2 row{};
    row.InterfaceLuid = a->Luid;
    if (GetIfEntry2(&row) || !row.InterfaceAndOperStatusFlags.HardwareInterface) continue;
    const auto* m = a->PhysicalAddress;
    char mac[18];
    std::snprintf(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4],
                  m[5]);
    char name[1024]{};
    WideCharToMultiByte(CP_UTF8, 0, row.Alias, -1, name, sizeof(name), nullptr, nullptr);
    Adapter adapter{{mac, {}}, name, wired, MagicEnabled(a->AdapterName)};
    for (auto* u = a->FirstUnicastAddress; u && a->OperStatus == IfOperStatusUp; u = u->Next) {
      if (u->DadState != IpDadStatePreferred || !u->Address.lpSockaddr ||
          u->Address.lpSockaddr->sa_family != AF_INET)
        continue;
      auto* ip = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr);
      adapter.endpoint.ipv4 = Address(ntohl(ip->sin_addr.s_addr)).to_string();
      break;
    }
    info.adapters.push_back(std::move(adapter));
  }
  std::stable_sort(info.adapters.begin(), info.adapters.end(),
                   [](const Adapter& a, const Adapter& b) { return a.wired && !b.wired; });
#endif
  return info;
}

std::optional<Endpoint> Parse(std::string mac, const std::string& ipv4) {
  for (auto& c : mac) {
    if (c == '-') c = ':';
    if (c >= 'a' && c <= 'f') c -= 'a' - 'A';
  }
  asio::error_code ec;
  const auto address = asio::ip::make_address_v4(ipv4, ec);
  if (!Bytes(mac) || ec || address.is_unspecified() || address.is_loopback() ||
      address.to_uint() >= 0xe0000000u || address.to_string() != ipv4)
    return {};
  return Endpoint{mac, ipv4};
}

std::array<uint8_t, 102> MagicPacket(const std::array<uint8_t, 6>& address) {
  std::array<uint8_t, 102> packet{};
  std::fill_n(packet.begin(), 6, 0xff);
  for (size_t i = 6; i < packet.size(); i += address.size())
    std::copy(address.begin(), address.end(), packet.begin() + i);
  return packet;
}

bool Send(const Endpoint& endpoint) {
  const auto mac = Bytes(endpoint.mac);
  if (!mac || !Parse(endpoint.mac, endpoint.ipv4)) return false;
  const auto packet = MagicPacket(*mac);
  const auto target = asio::ip::make_address_v4(endpoint.ipv4).to_uint();
  // Calculate the broadcast from a directly attached physical network only.
  // Never accept a destination, port or bytes from a signaling message.
  asio::io_context io;
  for (const auto& nic : lan::LocalIpInterfaces(true)) {
    if (!nic.prefix_length || nic.prefix_length >= 31) continue;
    asio::error_code ec;
    const auto local = asio::ip::make_address_v4(nic.address, ec);
    if (ec || local.to_uint() == target) continue;
    const uint32_t mask = UINT32_MAX << (32 - nic.prefix_length);
    if ((target & mask) != (local.to_uint() & mask) || !(target & ~mask) ||
        (target | mask) == UINT32_MAX)
      continue;
    using Udp = asio::ip::udp;
    Udp::socket socket(io);
    socket.open(Udp::v4(), ec);
    if (!ec) socket.bind({local, 0}, ec);
    if (!ec) socket.set_option(asio::socket_base::broadcast(true), ec);
    if (ec) continue;
    const Udp::endpoint dest(Address(local.to_uint() | ~mask), 9);
    bool sent = false;
    for (int i = 0; i < 3; ++i) {
      if (i) std::this_thread::sleep_for(200ms);
      if (socket.send_to(asio::buffer(packet), dest, 0, ec) == packet.size() && !ec) sent = true;
    }
    if (sent) return true;
  }
  return false;
}

bool Reachable(const std::string& host, unsigned port) {
  using Tcp = asio::ip::tcp;
  asio::io_context io;
  Tcp::resolver resolver(io);
  Tcp::socket socket(io);
  asio::steady_timer timer(io, 1500ms);
  bool ready = false;
  timer.async_wait([&](auto ec) {
    if (!ec) {
      resolver.cancel();
      asio::error_code ignored;
      socket.close(ignored);
      io.stop();
    }
  });
  resolver.async_resolve(host, std::to_string(port), [&](auto ec, auto endpoints) {
    if (ec) {
      timer.cancel();
      return;
    }
    asio::async_connect(socket, endpoints, [&](auto error, const auto&) {
      ready = !error;
      timer.cancel();
    });
  });
  io.run();
  return ready;
}

}  // namespace crossdesk::wol
