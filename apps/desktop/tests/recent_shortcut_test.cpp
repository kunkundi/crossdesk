#include "common/recent_shortcut.h"
#include "credential_store.h"
#include "thumbnail.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
using crossdesk::Thumbnail;
using History = std::vector<std::pair<std::string, Thumbnail::RecentConnection>>;

// This test must never touch the machine's password store.
namespace crossdesk::credential_store {
std::map<std::string, std::string> vault;
int reads = 0;
bool Available(Purpose) { return true; }
bool Load(Purpose, const std::string& target, Secret& secret, bool* missing) {
  ++reads;
  const auto found = vault.find(target);
  if (missing) *missing = found == vault.end();
  if (found == vault.end()) return false;
  secret.text = found->second;
  return true;
}
bool Save(Purpose, const std::string& target, const Secret& secret) {
  vault[target] = secret.text;
  return true;
}
bool Remove(Purpose, const std::string& target) {
  vault.erase(target);
  return true;
}
#ifdef __APPLE__
bool PrepareMacKeychain(const std::string&, const std::vector<std::string>&) { return false; }
#endif
}  // namespace crossdesk::credential_store

#define CHECK(condition) do { if (!(condition)) throw std::runtime_error(#condition); } while (0)

void CheckArguments() {
  using namespace crossdesk::shortcut;
  constexpr auto valid = "0123456789abcdef0123456789abcdef";
  const char* args[] = {"CrossDesk", "--recent-shortcut", valid, "--child"};
  std::string_view token;
  CHECK(ParseArguments(1, args, token) && token.empty());
  CHECK(!ParseArguments(2, args, token));
  CHECK(ParseArguments(3, args, token) && token == valid);
  CHECK(!ParseArguments(4, args, token) && token.empty());
  const char* mixed[] = {"CrossDesk", "--autostart", "--recent-shortcut", valid};
  CHECK(!ParseArguments(4, mixed, token));
  const char* malformed[] = {"CrossDesk", "--recent-shortcut", "192.0.2.1:52888"};
  CHECK(!ParseArguments(3, malformed, token));
  const char* inline_target[] = {"CrossDesk", "--recent-shortcut=123456789"};
  CHECK(!ParseArguments(2, inline_target, token));
  const char* login[] = {"CrossDesk", "--autostart"};
  CHECK(ParseArguments(2, login, token) && token.empty());
  CHECK(!ValidToken("0123456789abcdef0123456789abcdeG"));
}

void CheckHistory(const fs::path& root, const Thumbnail::LanTarget* lan) {
  using namespace crossdesk;
  const auto directory = root / "server-a" / "thumbnails";
  const auto id = lan ? Thumbnail::LanRecordId(lan->address, lan->port) : "123456789";
  const auto path = directory / (id + ".json");
  unsigned char key[16]{}, iv[16]{1};
  Thumbnail store(directory.string(), key, iv);
  History rows;
  const auto save = [&](const char* name, const char* password) {
    CHECK(store.SaveToThumbnail(nullptr, 0, 0, id, name, password,
        HostPlatform::Unknown, lan, store.RecordGeneration(id)) == 0);
    CHECK(store.LoadThumbnail(rows) == 0 && rows.size() == 1);
  };
  save("Office", "secret");
  const auto modified = fs::last_write_time(path);
  const auto before = credential_store::reads;
  const auto token = store.CreateShortcutToken(rows[0].second);
  CHECK(shortcut::ValidToken(token));
  CHECK(store.CreateShortcutToken(rows[0].second) == token);
  CHECK(fs::last_write_time(path) == modified);
  CHECK(store.ResolveShortcut(token, rows) == id);
  CHECK(credential_store::reads == before);
  CHECK(store.LoadConnectionPassword(id, Thumbnail::ConnectionOrigin::Foreground) == "secret");
  CHECK(store.ResolveShortcut(id, rows).empty());
  auto ambiguous = rows;
  ambiguous.push_back(rows[0]);
  CHECK(store.ResolveShortcut(token, ambiguous).empty());
  if (lan) {
    ambiguous.back().second.remote_id = "lan-" + Thumbnail::Digest("legacy device id");
    ambiguous.back().second.shortcut_nonce.clear();
    CHECK(store.ResolveShortcut(token, ambiguous).empty());
    auto dns = rows[0].second;
    dns.lan.address = "example.invalid";
    CHECK(!Thumbnail::SupportsShortcut(dns));
  }
  auto incoming = rows[0].second;
  incoming.controller_id = "987654321";
  CHECK(store.CreateShortcutToken(incoming).empty());

  save("Renamed", "");
  Thumbnail reopened(directory.string(), key, iv);
  CHECK(reopened.LoadThumbnail(rows) == 0);
  CHECK(reopened.ResolveShortcut(token, rows) == id);
  CHECK(reopened.LoadConnectionPassword(id, Thumbnail::ConnectionOrigin::Foreground).empty());
  const auto other = root / "server-b" / "thumbnails";
  Thumbnail switched(other.string(), key, iv);
  fs::copy_file(path, other / path.filename());
  CHECK(switched.ResolveShortcut(token, rows).empty());
  unsigned char another_iv[16]{2};
  Thumbnail profile(directory.string(), key, another_iv);
  CHECK(profile.ResolveShortcut(token, rows).empty());

  const auto metadata = nlohmann::json::parse(std::ifstream(path));
  CHECK(!metadata.contains("password"));
  auto changed = metadata;
  changed["shortcut_nonce"] = nullptr;
  std::ofstream(path) << changed;
  CHECK(store.ResolveShortcut(token, rows).empty());
  changed = metadata;
  if (lan) {
    changed["lan"]["port"] = lan->port + 1;
    std::ofstream(path) << changed;
    CHECK(store.ResolveShortcut(token, rows).empty());
    changed = metadata;
    changed["lan"]["address"] = "192.0.2.2";
  } else {
    changed["remote_id"] = "987654321";
  }
  std::ofstream(path) << changed;
  CHECK(store.ResolveShortcut(token, rows).empty());
  changed = metadata;
  changed["credential_store"] = "delete";
  std::ofstream(path) << changed;
  CHECK(store.ResolveShortcut(token, rows).empty());
  std::ofstream(path) << metadata;
  CHECK(store.DeleteThumbnail(id) == 0);
  CHECK(store.ResolveShortcut(token, rows).empty());
  const auto old_rows = rows;
  save("Office", "");
  CHECK(store.ResolveShortcut(token, old_rows).empty());
  CHECK(store.ResolveShortcut(token, rows).empty());
  const auto replacement = store.CreateShortcutToken(rows[0].second);
  CHECK(!replacement.empty() && replacement != token);
  CHECK(store.ResolveShortcut(replacement, rows) == id);
  CHECK(store.ResolveShortcut(token, rows).empty());
}

int main() {
  const auto root = fs::temp_directory_path() / ("crossdesk-shortcut-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  if (!fs::create_directory(root)) return 1;
  try {
    CheckArguments();
    CheckHistory(root / "id", nullptr);
    const Thumbnail::LanTarget ipv4{"192.0.2.1", 52888, {}};
    const Thumbnail::LanTarget ipv6{"2001:db8::1", 52889, {}};
    CheckHistory(root / "ipv4", &ipv4);
    CheckHistory(root / "ipv6", &ipv6);
    fs::remove_all(root);
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << " (test directory " << root << ")\n";
    return 1;
  }
}
