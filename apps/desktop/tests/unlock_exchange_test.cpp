#include <cstdlib>
#include <exception>
#include <iostream>
#include <string>

#include <nlohmann/json.hpp>

#include "runtime/unlock_exchange.h"

namespace {
using crossdesk::unlock::Offer;
using crossdesk::unlock::Password;

void Expect(bool ok, const char* message) {
  if (!ok) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

Offer MacOffer(const std::string& account = "macos:501:alice") {
  Offer offer;
  offer.nonce = std::string(64, 'a');
  offer.host_key = std::string(64, 'b');
  offer.account = account;
  return offer;
}

void TestAccounts() {
  auto mac = MacOffer();
  Expect(mac.IsMac() && !mac.IsLinux() && !mac.IsWindows(), "macOS account classification");
  Expect(mac.ValidAccount(), "valid macOS account");
  Expect(std::string(mac.MessageType()) == crossdesk::unlock::kMacType,
         "macOS message type");

  Expect(!MacOffer("macos:501:").ValidAccount(), "missing macOS user name");
  Expect(!MacOffer("macos:alice").ValidAccount(), "missing macOS UID");
  Expect(!MacOffer("macos:50x:alice").ValidAccount(), "non-numeric macOS UID");
  Expect(!MacOffer("macos:501:alice:extra").ValidAccount(), "extra macOS account field");
  Expect(!MacOffer("macos:501:alice\n").ValidAccount(), "control character in macOS account");
  auto blank_mac = MacOffer();
  blank_mac.allow_blank = true;
  Expect(!blank_mac.ValidAccount(), "macOS must not allow blank-password mode");

  Expect(MacOffer("S-1-5-21-1").IsWindows() && MacOffer("S-1-5-21-1").ValidAccount(),
         "Windows account remains valid");
  Expect(MacOffer("linux:1000:alice").IsLinux() &&
             MacOffer("linux:1000:alice").ValidAccount() &&
             !MacOffer("linux:1000:alice").IsWindows(),
         "Linux account classification remains valid");
  Expect(!MacOffer("linux:1000:alice").IsMac(), "Linux is not macOS");
}

void TestExchange() {
  auto recipient = crossdesk::unlock::Generate();
  auto mac = MacOffer();
  mac.recipient = recipient.encoded;
  const std::string route = R"(["signal",false,"example.test",9099,"host"])";
  Expect(mac.ValidAccount(), "macOS Offer account is valid");
  Expect(crossdesk::unlock::VaultTarget(mac, "device") ==
             crossdesk::unlock::VaultTarget(mac, "device"),
         "macOS vault target is deterministic");
  Expect(crossdesk::unlock::VaultTarget(mac, "device").rfind(
             "CrossDesk/MacUnlock/viewer/", 0) == 0,
         "macOS vault target has its own namespace");
  Expect(crossdesk::unlock::VaultTarget(mac, "device") !=
             crossdesk::unlock::VaultTarget(MacOffer("macos:501:bob"), "device"),
         "macOS vault target is bound to the account");

  const auto receipt = nlohmann::json::parse(mac.Receipt("accepted"));
  Expect(receipt.at(0) == "crossdesk.macos-unlock.result.v1",
         "macOS result has its own signed domain");
  Expect(mac.Transcript(route) != MacOffer("S-1-5-21-1").Transcript(route),
         "macOS transcript is domain separated from Windows");

  Password password;
  password.text.assign("pässword-🔐");
  auto sealed = crossdesk::unlock::Seal(mac, route, password);
  Password opened;
  Expect(crossdesk::unlock::Open(recipient, mac, route, sealed, opened),
         "macOS HPKE round trip");
  Expect(opened.text == password.text && !opened.blank, "decrypted macOS password");
  Expect(!crossdesk::unlock::Open(recipient, mac, R"(["lan","wrong"])", sealed, opened),
         "macOS Offer is bound to its route");

  Password blank;
  blank.blank = true;
  bool rejected_blank = false;
  try {
    (void)crossdesk::unlock::Seal(mac, route, blank);
  } catch (const std::exception&) {
    rejected_blank = true;
  }
  Expect(rejected_blank, "macOS must reject the blank-password sentinel");

  auto windows = MacOffer("S-1-5-21-1");
  windows.recipient = recipient.encoded;
  windows.allow_blank = true;
  Expect(windows.ValidAccount(), "Windows blank-password account remains valid");
  auto blank_packet = crossdesk::unlock::Seal(windows, route, blank);
  Password opened_blank;
  Expect(crossdesk::unlock::Open(recipient, windows, route, blank_packet, opened_blank) &&
             opened_blank.blank && opened_blank.text.empty(),
         "Windows blank-password sentinel is unchanged");
}
}  // namespace

int main() {
  TestAccounts();
  TestExchange();
  std::cout << "unlock exchange: PASS\n";
  return 0;
}
