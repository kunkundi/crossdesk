#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>
#include "common/identity_migration.h"
#ifndef _WIN32
#include <sys/stat.h>
#endif

using namespace crossdesk;
namespace migration = crossdesk::identity_migration;
template<class F> void Rejected(F action) {
  bool rejected = false;
  try { action(); } catch (const std::exception&) { rejected = true; }
  assert(rejected);
}
int main(int argc, char** argv) try {
  assert(argc == 2);
  const auto root = std::filesystem::absolute(argv[1]);
  assert(!std::filesystem::exists(root));
  // No profile initialization, directory creation or network is needed for status.
  assert(!migration::ReadUser(root).Pending() && !std::filesystem::exists(root));
  private_file::EnsureDirectory(root);
  private_file::Write(root / "not-a-directory", "synthetic");
  Rejected([&] { migration::ReadUser(root / "not-a-directory"); });
  const std::string configuration = "[Settings]\nenable_self_hosted=true\nsignal_server_host=https://A.EXAMPLE.:443/\nsignal_server_port=9099\n";
  const auto config = root / "config.ini";
  private_file::Write(config, configuration);
  credential_cache::CacheV3 cache{};
  cache.magic = credential_cache::kMagic;
  cache.version = credential_cache::kVersion;
  const std::string legacy = "123456789@abcd12";
  std::memcpy(cache.base.self_hosted_id, legacy.data(), legacy.size());
  cache.base.key[0] = 42;
  cache.checksum = credential_cache::Checksum(&cache, offsetof(credential_cache::CacheV3, checksum));
  const std::string bytes(reinterpret_cast<const char*>(&cache), sizeof(cache));
  const auto old = root / "secure_cache_v3.enc";
  private_file::Write(old, bytes);
  const auto table = root / ServerIdentityStore::kFile;
  auto profile = migration::ReadUser(root);
  assert(profile.Pending() && profile.endpoint == "a.example:443");
  assert(!std::filesystem::exists(table));
  assert(private_file::Read(config, false) == configuration && private_file::Read(old, false) == bytes);
  const auto summary = profile.Summary().dump();
  assert(summary.find("abcd12") == std::string::npos && summary.find("confirmation_required") != std::string::npos);
  const char* good[] = {"crossdesk", "--identity-migration", "reuse", "--scope", "user", "--server", "a.example:443", "--device", "123456789", "--check"};
  auto choice = migration::Parse(10, good);
  assert(choice.check && !choice.machine);
  const char* installed[] = {"crossdesk", "--identity-migration", "status", "--scope", "installed-user"};
  const auto installed_choice = migration::Parse(5, installed);
  assert(installed_choice.installed_user && !installed_choice.machine);
  profile.Choose(choice);
  assert(!profile.Pending() && profile.identities.Get(profile.endpoint).empty());
  assert(profile.identities.LoginIdentity(profile.endpoint) == legacy);
  assert(!std::filesystem::exists(table)); // --check validates only an in-memory copy.
  choice.server = "b.example:443";
  Rejected([&] { migration::ReadUser(root).Choose(choice); });
  choice.server = "a.example:443"; choice.device = "987654321";
  Rejected([&] { migration::ReadUser(root).Choose(choice); });
  choice.device = "123456789";
  private_file::Write(table, profile.identities.Data().dump());
  auto restarted = migration::ReadUser(root);
  assert(!restarted.Pending() && restarted.identities.Get(restarted.endpoint).empty());
  restarted.Choose(choice); // Repeating a deployment decision is idempotent.
  choice.action = "new";
  restarted.Choose(choice);
  assert(restarted.identities.LoginIdentity(restarted.endpoint).empty());
  assert(restarted.identities.LegacyIdentity() == legacy);
  restarted.identities.Put(restarted.endpoint, "987654321@efgh34");
  Rejected([&] { restarted.Choose(choice); }); // Do not overwrite an existing mapping.
  assert(private_file::Read(config, false) == configuration && private_file::Read(old, false) == bytes);
  const char* duplicate[] = {"crossdesk", "--identity-migration", "status", "--scope", "user", "--scope", "machine"};
  Rejected([&] { migration::Parse(7, duplicate); });
  const char* bad[] = {"crossdesk", "--identity-migration", "status", "--scope", "user", "--check"};
  Rejected([&] { migration::Parse(6, bad); });
  Rejected([&] { migration::LegacyCache(bytes.substr(1), true); });
  cache.pending_identity[0] = 'x';
  cache.checksum = credential_cache::Checksum(&cache, offsetof(credential_cache::CacheV3, checksum));
  Rejected([&] { migration::LegacyCache(std::string(reinterpret_cast<const char*>(&cache), sizeof(cache)), true); });
  ServerIdentityStore store; store.PreserveLegacy(legacy);
  Rejected([&] { migration::Profile("[Settings]\nenable_self_hosted=true\nsignal_server_host=bad host\nsignal_server_port=443\n", store); });
  // Preserve V2-only inputs, and do not follow a linked legacy credential file.
  const auto v2root = root / "v2";
  private_file::EnsureDirectory(v2root);
  private_file::Write(v2root / "config.ini", configuration);
  private_file::Write(v2root / "secure_cache_v2.enc", std::string(reinterpret_cast<const char*>(&cache.base), sizeof(cache.base)));
  assert(migration::ReadUser(v2root).Pending());
  std::error_code link_error;
  std::filesystem::create_hard_link(old, root / "linked-cache", link_error);
  if (link_error) throw std::runtime_error("test could not create hard link: " + link_error.message());
  Rejected([&] { private_file::ReadLegacy(root / "linked-cache"); });
#ifndef _WIN32
  const auto pipe = root / "pipe-cache";
  assert(mkfifo(pipe.c_str(), 0600) == 0);
  Rejected([&] { private_file::ReadLegacy(pipe); }); // Reject without waiting for a writer.
#endif
  std::cout << "offline migration: readonly status, explicit choices, restart, stale targets, pending password and linked files passed\n";
} catch (const std::exception& error) {
  std::cerr << "migration test failed: " << error.what() << '\n';
  return 1;
}
