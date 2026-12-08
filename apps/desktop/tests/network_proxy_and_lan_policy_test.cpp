#include <iostream>
#include <string>

#include "lan_interface_policy.h"
#include "proxy_settings.h"

namespace {

bool ExpectTrue(const char* name, bool value) {
  if (value) return true;
  std::cerr << "FAILED: " << name << '\n';
  return false;
}

bool ExpectEqual(const char* name, const std::string& actual,
                 const std::string& expected) {
  if (actual == expected) return true;
  std::cerr << "FAILED: " << name << " (got '" << actual << "', expected '"
            << expected << "')\n";
  return false;
}

}  // namespace

int main() {
  bool ok = true;

  // 1. Fake-IP / RFC 2544 range detection
  ok &= ExpectTrue("detects 198.18.0.1 Fake-IP",
                   crossdesk::lan::IsFakeIpOrBenchmarkIpv4("198.18.0.1"));
  ok &= ExpectTrue("detects 198.19.255.254 Fake-IP",
                   crossdesk::lan::IsFakeIpOrBenchmarkIpv4("198.19.255.254"));
  ok &= ExpectTrue("allows 198.17.255.255",
                   !crossdesk::lan::IsFakeIpOrBenchmarkIpv4("198.17.255.255"));
  ok &= ExpectTrue("allows 198.20.0.1",
                   !crossdesk::lan::IsFakeIpOrBenchmarkIpv4("198.20.0.1"));
  ok &= ExpectTrue("allows LAN 192.168.1.20",
                   !crossdesk::lan::IsFakeIpOrBenchmarkIpv4("192.168.1.20"));
  ok &= ExpectTrue("rejects malformed IP",
                   !crossdesk::lan::IsFakeIpOrBenchmarkIpv4("198.18.0"));

  // 2. TUN / proxy adapter name and description matching
  ok &= ExpectTrue("detects Meta/Wintun adapter",
                   crossdesk::lan::IsKnownTunOrProxyAdapterName(
                       "Meta", "Wintun Userspace Tunnel"));
  ok &= ExpectTrue("detects Mihomo/Clash/FlClash/sing-tun",
                   crossdesk::lan::IsKnownTunOrProxyAdapterName("Mihomo") &&
                       crossdesk::lan::IsKnownTunOrProxyAdapterName("Clash") &&
                       crossdesk::lan::IsKnownTunOrProxyAdapterName("FlClash") &&
                       crossdesk::lan::IsKnownTunOrProxyAdapterName("sing-tun"));
  ok &= ExpectTrue("detects utun4 and wg0",
                   crossdesk::lan::IsKnownTunOrProxyAdapterName("utun4") &&
                       crossdesk::lan::IsKnownTunOrProxyAdapterName("wg0"));
  ok &= ExpectTrue(
      "ignores physical Intel NIC",
      !crossdesk::lan::IsKnownTunOrProxyAdapterName(
          "Ethernet", "Intel(R) Ethernet Controller I225-V"));
  ok &= ExpectTrue(
      "avoids false positive on 'Metadata'",
      !crossdesk::lan::IsKnownTunOrProxyAdapterName(
          "Ethernet", "Metadata Virtual Driver"));

  // 3. LAN interface priority ranking
  const auto wired_rank = crossdesk::lan::LanInterfacePriorityRank(
      true, false, true, false, "192.168.1.10");
  const auto wifi_rank = crossdesk::lan::LanInterfacePriorityRank(
      false, true, true, false, "192.168.1.20");
  const auto other_hw_rank = crossdesk::lan::LanInterfacePriorityRank(
      false, false, true, false, "192.168.1.30");
  const auto virtual_rank = crossdesk::lan::LanInterfacePriorityRank(
      false, false, false, false, "172.17.0.1");
  const auto tun_rank = crossdesk::lan::LanInterfacePriorityRank(
      false, false, false, true, "10.0.0.2");
  const auto fake_rank = crossdesk::lan::LanInterfacePriorityRank(
      false, false, false, true, "198.18.0.1");
  ok &= ExpectTrue("strict ordering Wired < Wi-Fi < PhysicalOther < Virtual < TUN < Fake-IP",
                   wired_rank < wifi_rank && wifi_rank < other_hw_rank &&
                       other_hw_rank < virtual_rank && virtual_rank < tun_rank &&
                       tun_rank < fake_rank);

  // 4. Proxy host/port/credential normalization and validation
  ok &= ExpectEqual("trims whitespace and brackets on IPv6 host",
                    crossdesk::NormalizeProxyHost("  [::1] \t"), "::1");
  ok &= ExpectTrue("validates NONE proxy with empty endpoint",
                   crossdesk::ValidateProxySettings(
                       crossdesk::ProxyType::NONE, "", 0, "", ""));
  ok &= ExpectTrue("validates HTTP proxy with normalized bracketed IPv6",
                   crossdesk::IsValidProxyHost("::1") &&
                       crossdesk::IsValidProxyPort(7890) &&
                       crossdesk::ValidateProxySettings(
                           crossdesk::ProxyType::HTTP, "[::1]", 7890, "alice",
                           "s3cr3t"));
  std::string normalized;
  ok &= ExpectTrue("ValidateProxySettings writes normalized host",
                   crossdesk::ValidateProxySettings(
                       crossdesk::ProxyType::SOCKS5, " 127.0.0.1 ", 10808,
                       "", "", &normalized) &&
                       normalized == "127.0.0.1");
  ok &= ExpectTrue("rejects URL path or whitespace in host",
                   !crossdesk::IsValidProxyHost("127.0.0.1/path") &&
                       !crossdesk::IsValidProxyHost("127.0.0.1 80"));
  ok &= ExpectTrue("rejects invalid proxy ports",
                   !crossdesk::IsValidProxyPort(0) &&
                       !crossdesk::IsValidProxyPort(-1) &&
                       !crossdesk::IsValidProxyPort(65536));
  ok &= ExpectTrue("rejects CRLF and oversized credentials",
                   !crossdesk::IsValidProxyCredential("bad\r\nuser") &&
                       !crossdesk::IsValidProxyCredential(std::string(128, 'a')) &&
                       crossdesk::IsValidProxyCredential(std::string(127, 'a')));

  return ok ? 0 : 1;
}
