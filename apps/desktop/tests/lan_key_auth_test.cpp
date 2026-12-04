// Regression for the LAN key credential and its protected local allowlist.
#include "network/lan/lan_identity.h"
#include "network/lan/lan_key_auth.h"
#include "runtime/trusted_devices.h"

#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace {
using crossdesk::TrustedDevices;
using crossdesk::lan::Identity;
namespace auth = crossdesk::lan::key_auth;

void Check(bool ok, const char* detail) {
  if (!ok) throw std::runtime_error(detail);
}

struct Scratch {
  std::filesystem::path path = std::filesystem::temp_directory_path() /
      ("crossdesk-key-test-" + crossdesk::lan::RandomHex(16));
  Scratch() { Check(std::filesystem::create_directory(path), "scratch directory"); }
  ~Scratch() {
    std::error_code error;
    std::filesystem::remove_all(path, error);
  }
};

using Context = std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)>;
using Tls = std::unique_ptr<SSL, decltype(&SSL_free)>;

std::string NewChannelBinding(const Identity& identity, int version) {
  Context host(SSL_CTX_new(TLS_server_method()), SSL_CTX_free);
  Context controller(SSL_CTX_new(TLS_client_method()), SSL_CTX_free);
  Check(host && controller, "TLS contexts");
  Check(SSL_CTX_set_min_proto_version(host.get(), version) == 1 &&
        SSL_CTX_set_max_proto_version(host.get(), version) == 1, "TLS versions");
  Check(SSL_CTX_use_certificate_chain_file(host.get(), identity.certificate().string().c_str()) == 1 &&
        SSL_CTX_use_PrivateKey_file(host.get(), identity.private_key().string().c_str(), SSL_FILETYPE_PEM) == 1,
        "LAN host identity");
  Tls server(SSL_new(host.get()), SSL_free), client(SSL_new(controller.get()), SSL_free);
  Check(server && client, "TLS channels");
  BIO *server_bio = nullptr, *client_bio = nullptr;
  Check(BIO_new_bio_pair(&server_bio, 0, &client_bio, 0) == 1, "TLS memory link");
  SSL_set_bio(server.get(), server_bio, server_bio);
  SSL_set_bio(client.get(), client_bio, client_bio);
  SSL_set_accept_state(server.get());
  SSL_set_connect_state(client.get());
  const auto advance = [](SSL* ssl) {
    if (SSL_is_init_finished(ssl)) return;
    const int result = SSL_do_handshake(ssl);
    if (result != 1) {
      const int error = SSL_get_error(ssl, result);
      Check(error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE, "TLS handshake");
    }
  };
  for (int i = 0; i < 32; ++i) {
    advance(client.get());
    advance(server.get());
    if (SSL_is_init_finished(server.get()) && SSL_is_init_finished(client.get())) break;
  }
  Check(SSL_is_init_finished(server.get()) && SSL_is_init_finished(client.get()), "TLS completion");
  const auto server_binding = auth::ExportBinding(server.get());
  Check(auth::IsHex(server_binding, 32) && server_binding == auth::ExportBinding(client.get()),
        "both sides must derive the same binding");
  return server_binding;
}
}  // namespace

int main() try {
  Scratch root;
  TrustedDevices controller(root.path / "controller", root.path / "old-controller");
  const auto pair = TrustedDevices::ParsePairingInfo(controller.PairingInfo("controller", "Client"));
  Check(pair && !pair->lan_key_allowed, "pairing must not carry the grant");
  const auto key = pair->public_key;
  const auto host_store = root.path / "host";
  const auto old_host = root.path / "old-host";
  {
    TrustedDevices host(host_store, old_host);
    host.Add(*pair);
    Check(!host.LanKeyDevice(key), "a known device is not implicitly granted key login");
    Check(!host.SetLanKeyAllowed(std::string(64, '0'), true), "unknown device must not be granted");
    Check(host.SetLanKeyAllowed(key, true), "explicit grant");
  }
  TrustedDevices host(host_store, old_host, true);
  Check(host.LanKeyDevice(key).has_value(), "grant persists across reload");
  Identity lan(root.path / "lan");
  lan.Load();
  const auto pin = lan.certificate_fingerprint();
  Check(auth::IsHex(pin, 32), "LAN host public-key pin");
  for (const auto* password : {"old123", "new321"})
    lan.SetPassword(password, Identity::RegisterPassword(password));
  Check(host.LanKeyDevice(key).has_value() && lan.certificate_fingerprint() == pin &&
        Identity::VerifyPassword(lan.verifier(), "new321") &&
        !Identity::VerifyPassword(lan.verifier(), "old123"), "rotation affects only password auth");

  for (const auto version : {TLS1_2_VERSION, TLS1_3_VERSION}) {
    const auto binding = NewChannelBinding(lan, version);
    const auto other_binding = NewChannelBinding(lan, version);
    Check(binding != other_binding, "new TLS channel must have a different binding");
    const auto request = crossdesk::lan::RandomHex(16);
    const auto nonce = TrustedDevices::Nonce();
    const auto transcript = auth::Transcript(binding, request, nonce, key);
    const auto signature = controller.Sign(transcript);
    Check(auth::Verify(key, signature, transcript), "valid LAN proof");
    Check(!auth::Verify(key, signature, auth::Transcript(other_binding, request, nonce, key)),
          "proof must not survive transfer to another WSS channel");
    Check(!auth::Verify(key, signature, auth::Transcript(binding, request, TrustedDevices::Nonce(), key)),
          "proof must not survive a fresh challenge");
    Check(!auth::Verify(key, signature, auth::Transcript(binding, crossdesk::lan::RandomHex(16), nonce, key)),
          "proof must not survive a new request");
    Check(!auth::Verify(key, signature, auth::Transcript({}, request, nonce, key)),
          "fail closed without channel binding");
    Check(!auth::Verify(host.PublicKey(), signature, transcript), "different signer cannot authenticate");
    Check(!auth::Verify(key, "bad", transcript), "malformed signature fails");
  }
  Check(host.SetLanKeyAllowed(key, false) && !host.LanKeyDevice(key), "revocation preserves pairing");
  auto forged_grant = *pair;
  forged_grant.lan_key_allowed = true;
  host.Remove(key);
  host.Add(forged_grant);
  Check(host.Contains(key) && !host.LanKeyDevice(key), "remove and reimport must not restore grant");
  std::cout << "LAN key credential: persistence, rotation, revoked grants, TLS 1.2/1.3 and proof binding passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
