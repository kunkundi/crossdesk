#include "lan_session_manager.h"
#include "private_file.h"

#include <filesystem>
#include <iostream>
#include <stdexcept>

#ifdef _WIN32
#include <winsock2.h>
#endif

namespace {
using crossdesk::lan::Adapter;
using crossdesk::lan::AdapterIds;
using crossdesk::lan::Identity;
using crossdesk::lan::Interface;
using crossdesk::lan::ListenerIpInterfaces;
using crossdesk::lan::ListenerPolicy;
using crossdesk::lan::SelectedIpInterfaces;
using crossdesk::private_file::Read;
using crossdesk::private_file::Write;
using nlohmann::json;
namespace fs = std::filesystem;

void Expect(bool result, const char* message) {
  if (!result) throw std::runtime_error(message);
}

template <typename F>
void ExpectFailure(F&& callback, const char* message) {
  try {
    callback();
  } catch (const std::exception&) {
    return;
  }
  throw std::runtime_error(message);
}

struct Profile {
  const fs::path path = fs::temp_directory_path() /
      ("crossdesk-lan-listener-test-" + crossdesk::lan::RandomHex(12));
  ~Profile() {
    std::error_code ignored;
    fs::remove_all(path, ignored);
  }
};

std::vector<std::string> Addresses(const std::vector<Interface>& interfaces) {
  std::vector<std::string> addresses;
  for (const auto& ip : interfaces) addresses.push_back(ip.address);
  return addresses;
}

void AdapterMembershipTest() {
  // Synthetic OS snapshot. The ID and friendly name are deliberately distinct,
  // as on Windows, and two interfaces have the same display name.
  constexpr const char* tailnet_id = "{12345678-0000-0000-0000-000000000001}";
  std::vector<Adapter> adapters{
      {"eth0", "Tailscale", {{"192.168.4.14"}, {"fe80::2%3", 3}}},
      {tailnet_id, "Tailscale", {{"100.64.20.11"}, {"fd7a:115c:a1e0::7", 11}}},
      {"wifi0", "Wi-Fi", {}},
  };
  const AdapterIds selected{tailnet_id};
  Expect(Addresses(SelectedIpInterfaces(adapters, selected)) ==
             std::vector<std::string>{"100.64.20.11", "fd7a:115c:a1e0::7"},
         "Tailscale-only must use its IPv4 and IPv6 addresses, not its label");
  Expect(SelectedIpInterfaces(adapters, {"Tailscale"}).empty(),
         "a friendly label is not an adapter selector");

  // DHCP/IPv6 change without changing the ID; sharing one IP with another
  // selected adapter must not create duplicate acceptors.
  adapters[1].label = "Renamed tunnel";
  adapters[1].addresses = {{"100.64.20.12"}, {"fe80::2%11", 11}};
  adapters[0].addresses.push_back({"100.64.20.12"});
  Expect(Addresses(SelectedIpInterfaces(adapters, selected)) ==
             std::vector<std::string>{"100.64.20.12", "fe80::2%11"},
         "address rotation and display renaming must preserve membership");
  Expect(Addresses(SelectedIpInterfaces(adapters, {"eth0", tailnet_id})) ==
             std::vector<std::string>{"100.64.20.12", "192.168.4.14",
                                      "fe80::2%11", "fe80::2%3"},
         "shared IPs are deduplicated, distinct IPv6 scopes are preserved");
  Expect(SelectedIpInterfaces(adapters, {}).empty(),
         "an explicit empty selection must bind nothing");
  Expect(SelectedIpInterfaces(adapters, {"wifi0"}).empty(),
         "an offline adapter must bind nothing");
  adapters.erase(adapters.begin() + 1);
  Expect(SelectedIpInterfaces(adapters, selected).empty(),
         "a missing adapter must not fall back to other active adapters");
  adapters.push_back({tailnet_id, "Renamed tunnel", {{"100.64.20.13"}}});
  Expect(Addresses(SelectedIpInterfaces(adapters, selected)) ==
             std::vector<std::string>{"100.64.20.13"},
         "reappearing adapters must pick up the current address");
}

void PersistenceTest() {
  Profile profile;
  Identity identity(profile.path);
  identity.Load();
  Expect(identity.listener_policy() == ListenerPolicy{},
         "fresh profiles default to the legacy wildcard");
  const auto store = profile.path / "identity.json";
  auto state = json::parse(Read(store));
  state["settings"] = {{"listen_all", false},
                       {"address", "192.168.4.14"}, {"port", 53123u}};
  Write(store, state.dump());
  identity.Load();
  Expect(identity.listener_policy() == ListenerPolicy{false, std::nullopt},
         "legacy non-wildcard profiles retain automatic physical mode");
  Expect(identity.PortFor("192.168.4.14") == 53123 &&
             identity.settings().at("address") == "192.168.4.14",
         "legacy port and display IP migrate independently of adapters");
  Expect(!identity.settings().contains("listener_adapters"),
         "do not migrate the displayed address into a selection");

  state["settings"]["ports"] = {{"192.168.4.14", 53123u}, {"0.0.0.0", 53124u}};
  Write(store, state.dump());
  identity.Load();
  const ListenerPolicy manual{false, AdapterIds{"tailscale0"}};
  const ListenerPolicy none{false, AdapterIds{}};
  identity.SaveListenerPolicy(manual, {{"100.64.20.11", 53125u}});
  identity.Load();
  Expect(identity.listener_policy() == manual, "explicit selection survives reload");
  Expect(identity.settings().at("address") == "192.168.4.14" &&
             identity.PortFor("192.168.4.14") == 53123 &&
             identity.PortFor("100.64.20.11") == 53125 &&
             identity.PortFor("100.64.20.12") == 52888 &&
             identity.PortFor(crossdesk::lan::kAllInterfaces) == 53124,
         "old/display ports, new per-IP ports and the wildcard port stay independent");
  identity.SaveListenerPolicy({true, manual.selected}, {});
  identity.Load();
  Expect(identity.listen_all() && identity.listener_policy().selected == manual.selected,
         "wildcard retains the manual selection for later use");

  identity.SaveListenerPolicy(none, {});
  identity.Load();
  Expect(identity.listener_policy() == none && ListenerIpInterfaces(none).empty(),
         "explicit deny-all is distinct from the missing setting");
  const ListenerPolicy missing{false, AdapterIds{"no-such-test-adapter-id"}};
  Expect(ListenerIpInterfaces(missing).empty(),
         "an absent selected adapter never falls back to a legacy mode");

  const auto saved = Read(store);
  const auto backup = profile.path / "identity.backup";
  fs::rename(store, backup);
  fs::create_directory(store);
  ExpectFailure([&] { identity.SaveListenerPolicy(manual, {{"100.64.20.11", 53126u}}); },
                "an unwritable store must report save failure");
  Expect(identity.listener_policy() == none && identity.PortFor("100.64.20.11") == 53125,
         "a save failure must leave the existing policy and ports in memory");
  Expect(Read(backup) == saved, "a save failure must preserve the previous record");
  fs::remove(store);
  fs::rename(backup, store);

  identity.SaveListenerPolicy({false, std::nullopt}, {});
  identity.Load();
  Expect(!identity.settings().contains("listener_adapters"),
         "returning to automatic mode removes the explicit selection");
  state = json::parse(Read(store));
  for (const auto& invalid : {json(nullptr), json("tailscale0"), json::array({7}), json::array({""})}) {
    state["settings"]["listener_adapters"] = invalid;
    Write(store, state.dump());
    ExpectFailure([&] { identity.Load(); }, "malformed selection must fail closed");
  }
}
void NoIngressTest() {
  Profile profile;
  Identity identity(profile.path);
  identity.Load();
  const std::string password = "Abc012";
  identity.SetPassword(password, Identity::RegisterPassword(password));
  const ListenerPolicy none{false, AdapterIds{}};
  identity.SaveListenerPolicy(none, {});

  crossdesk::lan::SessionManager::Hooks hooks;
  hooks.error = [](const std::string& error) { throw std::runtime_error(error); };
  crossdesk::lan::SessionManager manager(profile.path, std::move(hooks));
  manager.Tick();
  Expect(!manager.listening(), "an empty selection must create no active listeners");
  const ListenerPolicy missing{false, AdapterIds{"no-such-test-adapter-id"}};
  manager.SetListenerPolicy(missing);
  Expect(manager.identity().listener_policy() == missing && !manager.listening(),
         "a missing selected adapter must not create a fallback listener");
  ExpectFailure([&] { manager.Configure("192.0.2.17", 53127); },
                "the port API must reject an address outside the policy");
  ExpectFailure([&] { manager.Configure(crossdesk::lan::kAllInterfaces, 53127); },
                "the port API must reject wildcard binding in manual mode");
  manager.SetListenerPolicy(none);
  Expect(!manager.listening() && !manager.ListeningOn("192.0.2.17"),
         "removing the last selected adapter must leave no incoming listener");
}
void ReadPolicyTest() {
  Profile profile;
  Expect(Identity::ReadListenerPolicy(profile.path) == ListenerPolicy{},
         "an unprovisioned profile reads as the legacy wildcard");
  Expect(Identity::ReadListenAll(profile.path),
         "settings can read the legacy listen mode without an identity");
  Expect(!fs::exists(profile.path),
         "reading the listener preference must not provision an identity");
  Identity identity(profile.path);
  identity.Load();
  const ListenerPolicy manual{false, AdapterIds{"tailscale0"}};
  identity.SaveListenerPolicy(manual, {});
  Expect(Identity::ReadListenerPolicy(profile.path) == manual,
         "settings can read a saved manual selection without loading TLS");
  Expect(!Identity::ReadListenAll(profile.path),
         "the static reader keeps reporting non-wildcard mode");
  auto state = json::parse(Read(profile.path / "identity.json"));
  state["settings"]["listener_adapters"] = json::array({7});
  Write(profile.path / "identity.json", state.dump());
  ExpectFailure([&] { (void)Identity::ReadListenerPolicy(profile.path); },
                "a malformed saved selection must fail closed before settings apply");
}
}  // namespace

int main() {
#ifdef _WIN32
  WSADATA data{};
  if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 1;
#endif
  try {
    AdapterMembershipTest();
    PersistenceTest();
    NoIngressTest();
    ReadPolicyTest();
    std::cout << "LAN listener policy tests passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
