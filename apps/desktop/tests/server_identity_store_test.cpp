#ifdef NDEBUG
#undef NDEBUG
#endif

#include "common/server_identity_store.h"
#include "history_server_endpoint.h"
#include "gui/runtime/local_host_status.h"

#include <cassert>
#include <iostream>

using crossdesk::ServerIdentityStore;

int main() {
  using crossdesk::HistoryServerEndpoint;
  assert(HistoryServerEndpoint("EXAMPLE.com.", 443) ==
         HistoryServerEndpoint("wss://example.com:443/", 9099));
  assert(HistoryServerEndpoint("https://example.com/path", 443) ==
         HistoryServerEndpoint("example.com/path", 443));
  assert(HistoryServerEndpoint("[0:0:0:0:0:0:0:1]", 443) ==
         HistoryServerEndpoint("[::1]", 443));
  assert(HistoryServerEndpoint("example.com/Path", 443) !=
         HistoryServerEndpoint("example.com/path", 443));
  const auto a = HistoryServerEndpoint("a.example", 443);
  const auto b = HistoryServerEndpoint("b.example", 443);
  const std::string alice = "123456789@abcdef", bob = "987654321@fedcba";
  ServerIdentityStore store;
  store.PreserveLegacy(alice);
  assert(store.Get(a).empty() && store.Get(b).empty());
  store.Put(a, alice);
  assert(store.Get(HistoryServerEndpoint("https://A.EXAMPLE.:443", 9099)) == alice);
  assert(store.Get(b).empty());  // B must register, rather than authenticate as A.
  store.Put(b, bob);
  // Serialize across restarts and the Windows shared identity snapshot.
  ServerIdentityStore restarted(nlohmann::json::parse(store.Data().dump()));
  assert(restarted.Get(a) == alice && restarted.Get(b) == bob);
  assert(restarted.Get(HistoryServerEndpoint("a.example", 444)).empty());
  assert(restarted.Get("a.example:443/other-route").empty());
  assert(restarted.Data().at("unscoped_identity") == alice);
  restarted.Put(a, "123456789@ghijkl");  // A password rotation leaves B untouched.
  assert(restarted.Get(b) == bob);
  const auto before = restarted.Data();
  for (const auto& invalid : {std::string{}, std::string("bad"),
                             std::string("abcdefghi@abcdef")}) {
    bool rejected = false;
    try { restarted.Put(a, invalid); } catch (const std::exception&) { rejected = true; }
    assert(rejected && restarted.Data() == before);
  }
  bool rejected = false;
  try {
    ServerIdentityStore corrupted({{"version", 1}, {"identities", {{a, "bad"}}}});
  } catch (const std::exception&) { rejected = true; }
  assert(rejected);
  rejected = false;
  try { restarted.Put(std::string(65536, 'x'), alice); }
  catch (const std::exception&) { rejected = true; }
  assert(rejected && restarted.Data() == before);
  ServerIdentityStore legacy;
  legacy.PreserveLegacy(alice);
  assert(legacy.RequiresLegacyConfirmation(a) && legacy.RequiresLegacyConfirmation(b));
  assert(legacy.LoginIdentity(a).empty() && legacy.Get(a).empty());
  ServerIdentityStore cancelled(nlohmann::json::parse(legacy.Data().dump()));
  assert(cancelled.RequiresLegacyConfirmation(a)); // Restart/cancel cannot register.
  legacy.ChooseLegacy(a, true);
  assert(legacy.Get(a).empty() && legacy.LoginIdentity(a) == alice);
  assert(legacy.RequiresLegacyConfirmation(b) && legacy.LoginIdentity(b).empty());
  ServerIdentityStore consent(nlohmann::json::parse(legacy.Data().dump()));
  assert(consent.LoginIdentity(a) == alice && consent.RequiresLegacyConfirmation(b));
  const auto consent_before = consent.Data();
  rejected = false;
  try { consent.Put(a, bob); } catch (const std::exception&) { rejected = true; }
  assert(rejected && consent.Data() == consent_before);
  consent.ChooseLegacy(a, false); // Explicit registration after an old-ID rejection.
  assert(consent.LoginIdentity(a).empty() && consent.LegacyIdentity() == alice);
  consent.Put(a, bob);
  assert(consent.Get(a) == bob && consent.RequiresLegacyConfirmation(b));
  legacy.ChooseLegacy(b, false);
  legacy.Put(b, bob);
  assert(legacy.Get(a).empty() && legacy.LoginIdentity(a) == alice);
  legacy.Put(a, alice); // Only a successful authentication makes this binding active.
  assert(legacy.Get(a) == alice && legacy.Get(b) == bob);
  assert(legacy.Data().at("legacy_server") == a && legacy.LegacyIdentity() == alice);
  const auto c = HistoryServerEndpoint("c.example", 443);
  assert(!legacy.RequiresLegacyConfirmation(c) && legacy.LoginIdentity(c).empty());
  ServerIdentityStore transferred(nlohmann::json::parse(legacy.Data().dump()));
  assert(transferred.Get(a) == alice && transferred.Get(b) == bob);
  assert(!transferred.RequiresLegacyConfirmation(c));
  const auto transferred_before = transferred.Data();
  rejected = false;
  try { transferred.ChooseLegacy(a, true); } catch (const std::exception&) { rejected = true; }
  assert(rejected && transferred.Data() == transferred_before);
  for (const auto& corrupt : {
      nlohmann::json{{"version",1},{"identities",nlohmann::json::object()},{"unscoped_identity","bad"}},
      nlohmann::json{{"version",1},{"identities",nlohmann::json::object()},{"unscoped_identity",alice},{"legacy_choices",{{a,"auto"}}}},
      nlohmann::json{{"version",1},{"identities",nlohmann::json::object()},{"unscoped_identity",alice},{"legacy_server",42}}}) {
    rejected = false;
    try { ServerIdentityStore invalid(corrupt); } catch (const std::exception&) { rejected = true; }
    assert(rejected);
  }
  ServerIdentityStore fresh;
  assert(!fresh.RequiresLegacyConfirmation(a));
  fresh.PreserveLegacy(alice);
  const auto fresh_before = fresh.Data();
  rejected = false;
  try { fresh.ChooseLegacy(std::string(65536, 'x'), true); }
  catch (const std::exception&) { rejected = true; }
  assert(rejected && fresh.Data() == fresh_before);
  crossdesk::LocalHostStatus host;
  assert(!host.server_identities_dirty); // An older host may omit this field.
  host.Merge({{"server_identities", consent.Data()}, {"legacy_identity_pending", true}});
  assert(host.server_identities_dirty);
  host.Merge({{"online", false}}); // Heartbeats must retain deferred/failed writes.
  assert(host.server_identities_dirty && host.values.at("server_identities") == consent.Data());
  host.server_identities_dirty = false; // The frontend committed this section.
  host.Merge({{"server_identities", consent.Data()}});
  assert(!host.server_identities_dirty);
  host.Merge({{"server_identities", transferred.Data()}, {"legacy_identity_pending", false}});
  assert(host.server_identities_dirty && !host.values.at("legacy_identity_pending").get<bool>());
  host.Reset(); // Reattachment must not retain another host's migration state.
  assert(!host.server_identities_dirty && host.values.empty());
  std::cout << "server identity isolation, restart, migration and validation passed\n";
}
