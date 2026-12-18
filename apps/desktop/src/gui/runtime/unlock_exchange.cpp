#include "runtime/unlock_exchange.h"

#include <openssl/hpke.h>
#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <stdexcept>
#include <vector>

namespace crossdesk::unlock {
namespace {
constexpr OSSL_HPKE_SUITE suite{OSSL_HPKE_KEM_ID_X25519, OSSL_HPKE_KDF_ID_HKDF_SHA256,
                                OSSL_HPKE_AEAD_ID_AES_GCM_128};
using Context = std::unique_ptr<OSSL_HPKE_CTX, decltype(&OSSL_HPKE_CTX_free)>;
void Require(bool value) {
  if (!value) throw std::runtime_error("Invalid unlock exchange");
}

std::string Hex(const unsigned char* data, size_t size) {
  constexpr char digits[] = "0123456789abcdef";
  std::string out(size * 2, '0');
  for (size_t i = 0; i < size; ++i) {
    out[2 * i] = digits[data[i] >> 4];
    out[2 * i + 1] = digits[data[i] & 15];
  }
  return out;
}
std::vector<unsigned char> Decode(const std::string& text, size_t min, size_t max) {
  Require(text.size() % 2 == 0 && text.size() / 2 >= min && text.size() / 2 <= max);
  auto digit = [](char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    throw std::runtime_error("Invalid unlock encoding");
  };
  std::vector<unsigned char> out(text.size() / 2);
  for (size_t i = 0; i < out.size(); ++i) out[i] = digit(text[2 * i]) * 16 + digit(text[2 * i + 1]);
  return out;
}
}  // namespace

bool Offer::ValidAccount() const {
  if (account.size() > 184) return false;
  if (IsMac()) {
    // macOS currently has no supported blank-password path.
    if (allow_blank) return false;
    const auto separator = account.find(':', 6);
    if (separator == std::string::npos || separator == 6 || separator + 1 == account.size() ||
        account.find_first_not_of("0123456789", 6) != separator ||
        account.find(':', separator + 1) != std::string::npos) return false;
  } else if (IsLinux()) {
    if (allow_blank) return false;
    const auto separator = account.find(':', 6);
    if (separator == std::string::npos || separator == 6 || separator + 1 == account.size() ||
        account.find_first_not_of("0123456789", 6) != separator) return false;
  } else {
    return account.compare(0, 4, "S-1-") == 0;
  }
  // Account identifiers may contain non-ASCII names, but never line breaks or controls.
  return std::none_of(account.begin(), account.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

std::string Offer::Receipt(const std::string& outcome) const {
  const char* domain = IsLinux() ? "crossdesk.linux-unlock.result.v1"
                    : IsMac()   ? "crossdesk.macos-unlock.result.v1"
                                : "crossdesk.windows-unlock.result.v2";
  return nlohmann::json::array({domain, nonce, outcome}).dump();
}

std::string Offer::Transcript(const std::string& route) const {
  auto transcript = nlohmann::json::array(
      {IsLinux() ? "crossdesk.linux-unlock.v1"
                 : IsMac() ? "crossdesk.macos-unlock.v1" : "crossdesk.windows-unlock.v2",
       nonce, host_key, recipient, account, route});
  if (allow_blank) transcript.push_back("blank_password");
  return transcript.dump();
}
std::string VaultTarget(const Offer& offer, const std::string& device) {
  auto scope = nlohmann::json::array({device, offer.host_key, offer.account}).dump();
  unsigned char digest[SHA256_DIGEST_LENGTH];
  SHA256(reinterpret_cast<const unsigned char*>(scope.data()), scope.size(), digest);
  return (offer.IsLinux() ? "CrossDesk/LinuxUnlock/viewer/"
          : offer.IsMac() ? "CrossDesk/MacUnlock/viewer/"
                          : "CrossDesk/WindowsUnlock/viewer/") +
         Hex(digest, sizeof(digest));
}
Recipient Generate() {
  std::array<unsigned char, 32> pub{};
  size_t size = pub.size();
  EVP_PKEY* key = nullptr;
  Require(OSSL_HPKE_keygen(suite, pub.data(), &size, &key, nullptr, 0, nullptr, nullptr) == 1);
  return {{key, EVP_PKEY_free}, Hex(pub.data(), size)};
}
nlohmann::json Seal(const Offer& offer, const std::string& route, const Password& value) {
  Require(value.Valid() && (!value.blank || (offer.allow_blank && offer.IsWindows())));
  // A single encrypted NUL cannot collide with a valid password. Keep rejecting
  // zero-length plaintext, including on peers without the signed capability.
  const auto password = value.blank ? std::string_view("\0", 1) : std::string_view(value.text);
  auto pub = Decode(offer.recipient, 32, 32);
  auto info = offer.Transcript(route);
  Context ctx(
      OSSL_HPKE_CTX_new(OSSL_HPKE_MODE_BASE, suite, OSSL_HPKE_ROLE_SENDER, nullptr, nullptr),
      OSSL_HPKE_CTX_free);
  std::array<unsigned char, 32> enc{};
  size_t n = enc.size(), size = OSSL_HPKE_get_ciphertext_size(suite, password.size());
  std::vector<unsigned char> ciphertext(size);
  Require(ctx &&
          OSSL_HPKE_encap(ctx.get(), enc.data(), &n, pub.data(), pub.size(),
                          reinterpret_cast<const unsigned char*>(info.data()), info.size()) == 1 &&
          OSSL_HPKE_seal(ctx.get(), ciphertext.data(), &size, nullptr, 0,
                         reinterpret_cast<const unsigned char*>(password.data()),
                         password.size()) == 1);
  return {{"enc", Hex(enc.data(), n)}, {"ciphertext", Hex(ciphertext.data(), size)}};
}
bool Open(const Recipient& recipient, const Offer& offer, const std::string& route,
          const nlohmann::json& payload, Password& result) {
  auto enc = Decode(payload.at("enc"), 32, 32);
  auto ct = Decode(payload.at("ciphertext"), 17, 1040);
  auto info = offer.Transcript(route);
  Context ctx(
      OSSL_HPKE_CTX_new(OSSL_HPKE_MODE_BASE, suite, OSSL_HPKE_ROLE_RECEIVER, nullptr, nullptr),
      OSSL_HPKE_CTX_free);
  size_t n = ct.size();
  result.text.resize(n);
  if (!ctx ||
      OSSL_HPKE_decap(ctx.get(), enc.data(), enc.size(), recipient.key.get(),
                      reinterpret_cast<const unsigned char*>(info.data()), info.size()) != 1 ||
      OSSL_HPKE_open(ctx.get(), reinterpret_cast<unsigned char*>(result.text.data()), &n, nullptr,
                     0, ct.data(), ct.size()) != 1)
    return false;
  result.text.resize(n);
  result.blank = offer.allow_blank && offer.IsWindows() && n == 1 && result.text[0] == '\0';
  if (result.blank) result.text.clear();
  return result.Valid();
}
}  // namespace crossdesk::unlock
