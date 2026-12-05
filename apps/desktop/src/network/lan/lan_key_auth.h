#ifndef _LAN_KEY_AUTH_H_
#define _LAN_KEY_AUTH_H_

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/ssl.h>

namespace crossdesk::lan::key_auth {
inline constexpr std::string_view kDomain = "crossdesk.lan.key-auth.v1";
inline constexpr std::string_view kExporter = "EXPORTER-CrossDesk-LAN-Key-Auth-v1";

inline bool IsHex(std::string_view text, size_t bytes) {
  if (text.size() != 2 * bytes) return false;
  for (const char c : text)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  return true;
}

// Compute locally on the accepted WSS connection. Never send the exporter on
// the wire; the two peers bind their proofs to their own TLS session.
inline std::string ExportBinding(SSL* tls) {
  std::array<unsigned char, 32> binding{};
  if (!tls || SSL_export_keying_material(tls, binding.data(), binding.size(),
          kExporter.data(), kExporter.size(), nullptr, 0, 0) != 1)
    return {};
  constexpr char hex[] = "0123456789abcdef";
  std::string result;
  result.reserve(2 * binding.size());
  for (const auto byte : binding) {
    result.push_back(hex[byte >> 4]);
    result.push_back(hex[byte & 0xf]);
  }
  return result;
}

inline std::string Transcript(std::string_view binding, std::string_view request,
                              std::string_view nonce, std::string_view public_key) {
  if (!IsHex(binding, 32) || !IsHex(request, 16) || !IsHex(nonce, 32) ||
      !IsHex(public_key, 32)) return {};
  return nlohmann::json::array({kDomain, binding, request, nonce, public_key}).dump();
}

inline bool Verify(std::string_view public_key, std::string_view signature,
                   std::string_view transcript) {
  if (!IsHex(public_key, 32) || !IsHex(signature, 64) || transcript.empty()) return false;
  const auto decode = [](std::string_view hex, auto& out) {
    const auto nibble = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    for (size_t i = 0; i < out.size(); ++i)
      out[i] = static_cast<unsigned char>(nibble(hex[i * 2]) * 16 + nibble(hex[i * 2 + 1]));
  };
  std::array<unsigned char, 32> key_bytes{};
  std::array<unsigned char, 64> signature_bytes{};
  decode(public_key, key_bytes);
  decode(signature, signature_bytes);
  std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
      EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, key_bytes.data(), key_bytes.size()),
      EVP_PKEY_free);
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
  return key && context &&
         EVP_DigestVerifyInit(context.get(), nullptr, nullptr, nullptr, key.get()) == 1 &&
         EVP_DigestVerify(context.get(), signature_bytes.data(), signature_bytes.size(),
             reinterpret_cast<const unsigned char*>(transcript.data()), transcript.size()) == 1;
}
}  // namespace crossdesk::lan::key_auth

#endif
