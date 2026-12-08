#include "proxy_settings.h"

#include <minirtc.h>
#include <openssl/rand.h>
#include <cstdlib>
#include <string_view>
#include <vector>
#include "common/credential_store.h"

#ifdef _WIN32
#include <windows.h>
#include <wincrypt.h>
#include <winhttp.h>
#include "common/private_file.h"
#elif defined(__APPLE__)
#include <SystemConfiguration/SystemConfiguration.h>
#endif

namespace crossdesk {
namespace {
using credential_store::Secret;
constexpr auto purpose = credential_store::Purpose::Connection;
bool ValidRef(const std::string& ref) {
  return ref.size() == 32 && ref.find_first_not_of("0123456789abcdef") == ref.npos;
}
std::string Hex(const unsigned char* bytes, size_t size) {
  constexpr char digits[] = "0123456789abcdef";
  std::string out;
  for (size_t i = 0; i < size; ++i) {
    out += digits[bytes[i] >> 4];
    out += digits[bytes[i] & 15];
  }
  return out;
}
std::string Key(const ProxySettings& proxy) { return "CrossDesk/proxy/" + proxy.credential; }
std::string Prefix(const ProxySettings& proxy) { return proxy.url + "\n" + proxy.username + "\n"; }
#ifdef _WIN32
std::filesystem::path SecretFile(const std::filesystem::path& directory, const ProxySettings& proxy) {
  return directory / ("proxy-" + proxy.credential + ".dpapi");
}
bool Decrypt(const std::string& hex, Secret& result) {
  if (hex.empty() || hex.size() > 16384 || hex.size() % 2 ||
      hex.find_first_not_of("0123456789abcdef") != hex.npos) return false;
  std::vector<unsigned char> bytes;
  for (size_t i = 0; i < hex.size(); i += 2)
    bytes.push_back(static_cast<unsigned char>(std::stoul(hex.substr(i, 2), nullptr, 16)));
  DATA_BLOB input{static_cast<DWORD>(bytes.size()), bytes.data()}, output{};
  if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &output)) return false;
  result.text.assign(reinterpret_cast<char*>(output.pbData), output.cbData);
  SecureZeroMemory(output.pbData, output.cbData);
  LocalFree(output.pbData);
  return true;
}
#endif
}  // namespace

bool ValidProxySettings(const ProxySettings& p) {
  char url[MiniRtcSignalingProxyCapacity]{};
  if (p.mode == ProxyMode::Off) return p.url.empty() && p.username.empty() && p.credential.empty();
  if (!p.Full() && p.mode != ProxyMode::SignalingOnly) return false;
  const auto normalize = p.Full() ? MiniRtcNormalizeNetworkProxy : MiniRtcNormalizeSignalingProxy;
  return !p.url.empty() && normalize(p.url.data(), p.url.size(), url, sizeof(url)) == 0 &&
         p.url == url && p.username.size() <= 255 &&
         p.username.find_first_of("\r\n") == p.username.npos &&
         p.username.find('\0') == p.username.npos &&
         (p.url.rfind("http://", 0) != 0 || p.username.find(':') == p.username.npos) &&
         (p.username.empty() ? p.credential.empty() : p.mode == ProxyMode::Manual && ValidRef(p.credential));
}

bool SaveProxyPassword(ProxySettings& p, const std::filesystem::path& directory,
                       const std::string& password) {
  unsigned char id[16];
  if ((p.url.rfind("socks5://", 0) == 0 && !p.username.empty() && password.empty()) ||
      password.size() > 255 || password.find('\0') != password.npos ||
      RAND_bytes(id, sizeof(id)) != 1) return false;
  p.credential = Hex(id, sizeof(id));
  if (!ValidProxySettings(p)) return false;
  Secret entry;
  entry.text = Prefix(p) + password;
#ifdef _WIN32
  DATA_BLOB input{static_cast<DWORD>(entry.text.size()), reinterpret_cast<BYTE*>(entry.text.data())}, output{};
  if (!CryptProtectData(&input, L"CrossDesk proxy", nullptr, nullptr, nullptr,
        CRYPTPROTECT_UI_FORBIDDEN | CRYPTPROTECT_LOCAL_MACHINE, &output)) return false;
  const auto hex = Hex(output.pbData, output.cbData);
  LocalFree(output.pbData);
  try { private_file::Write(SecretFile(directory, p), hex); return true; }
  catch (...) { return false; }
#else
  return credential_store::Save(purpose, Key(p), entry);
#endif
}
bool LoadProxyPassword(const ProxySettings& p, const std::filesystem::path& directory,
                       std::string& password) {
  password.clear();
  if (!ValidProxySettings(p)) return false;
  if (p.username.empty()) return true;
  Secret entry;
#ifdef _WIN32
  if (!Decrypt(ExportProxyCredential(p, directory), entry)) return false;
#else
  if (!credential_store::Load(purpose, Key(p), entry)) return false;
#endif
  const auto prefix = Prefix(p);
  if (entry.text.compare(0, prefix.size(), prefix) != 0) return false;
  password = entry.text.substr(prefix.size());
  return password.size() <= 255;
}
void RemoveProxyPassword(const ProxySettings& p, const std::filesystem::path& directory) {
  if (!ValidRef(p.credential)) return;
#ifdef _WIN32
  std::error_code ec;
  std::filesystem::remove(SecretFile(directory, p), ec);
#else
  credential_store::Remove(purpose, Key(p));
#endif
}

#ifdef _WIN32
std::string ExportProxyCredential(const ProxySettings& p, const std::filesystem::path& directory) {
  if (!ValidRef(p.credential)) return {};
  try { return private_file::Read(SecretFile(directory, p)); } catch (...) { return {}; }
}
bool ImportProxyCredential(const ProxySettings& p, const std::filesystem::path& directory,
                           const std::string& encrypted) {
  if (!ValidProxySettings(p)) return false;
  if (p.credential.empty()) return encrypted.empty();
  Secret secret;
  if (!Decrypt(encrypted, secret) || secret.text.rfind(Prefix(p), 0) != 0) return false;
  if (ExportProxyCredential(p, directory) == encrypted) return true;
  try { private_file::Write(SecretFile(directory, p), encrypted); return true; }
  catch (...) { return false; }
}
#endif

std::optional<std::string> FixedSystemProxy() {
  std::string selected;
#ifdef _WIN32
  WINHTTP_CURRENT_USER_IE_PROXY_CONFIG cfg{};
  if (!WinHttpGetIEProxyConfigForCurrentUser(&cfg)) return {};
  std::wstring raw = cfg.lpszProxy ? cfg.lpszProxy : L"";
  const bool pac = cfg.lpszAutoConfigUrl != nullptr;
  GlobalFree(cfg.lpszAutoConfigUrl);
  GlobalFree(cfg.lpszProxy);
  GlobalFree(cfg.lpszProxyBypass);
  if (pac || raw.empty()) return {};
  std::string entries;
  entries.reserve(raw.size());
  for (wchar_t c : raw) {
    if (c > 127) return {};
    entries.push_back(static_cast<char>(c));
  }
  if (entries.find('=') == entries.npos) selected = entries;
  else {
    size_t start = 0;
    while (start < entries.size()) {
      const auto end = entries.find_first_of("; ", start);
      auto item = entries.substr(start, end - start);
      if (item.rfind("https=", 0) == 0) { selected = item.substr(6); break; }
      if (item.rfind("socks=", 0) == 0) selected = "socks5://" + item.substr(6);
      if (end == entries.npos) break;
      start = end + 1;
    }
  }
#elif defined(__APPLE__)
  const auto settings = SCDynamicStoreCopyProxies(nullptr);
  if (!settings) return {};
  auto number = [&](CFStringRef key) {
    auto value = static_cast<CFNumberRef>(CFDictionaryGetValue(settings, key));
    int n = 0;
    if (value && CFGetTypeID(value) == CFNumberGetTypeID()) CFNumberGetValue(value, kCFNumberIntType, &n);
    return n;
  };
  auto endpoint = [&](CFStringRef enabled, CFStringRef host, CFStringRef port, const char* scheme) {
    auto value = static_cast<CFStringRef>(CFDictionaryGetValue(settings, host));
    char text[512];
    if (number(enabled) && value && CFGetTypeID(value) == CFStringGetTypeID() &&
        CFStringGetCString(value, text, sizeof(text), kCFStringEncodingUTF8)) {
      std::string addr = text;
      if (addr.find(':') != addr.npos && addr[0] != '[') addr = "[" + addr + "]";
      selected = scheme + addr + ":" + std::to_string(number(port));
    }
  };
  if (!number(kSCPropNetProxiesProxyAutoConfigEnable) && !number(kSCPropNetProxiesProxyAutoDiscoveryEnable)) {
    endpoint(kSCPropNetProxiesHTTPSEnable, kSCPropNetProxiesHTTPSProxy, kSCPropNetProxiesHTTPSPort, "http://");
    if (selected.empty()) endpoint(kSCPropNetProxiesSOCKSEnable, kSCPropNetProxiesSOCKSProxy,
                                  kSCPropNetProxiesSOCKSPort, "socks5://");
  }
  CFRelease(settings);
#else
  for (const char* name : {"https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY"}) {
    const char* value = std::getenv(name);
    if (value && *value) { selected = value; break; }
  }
#endif
  char url[MiniRtcSignalingProxyCapacity];
  if (selected.empty() || MiniRtcNormalizeNetworkProxy(selected.data(), selected.size(), url, sizeof(url)) != 0)
    return {};
  return std::string(url);
}
}  // namespace crossdesk
