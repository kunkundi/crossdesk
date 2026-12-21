#include "runtime/power_policy.h"

#include "private_file.h"

namespace crossdesk::power {
namespace {
// Match private_file::Read so every successfully saved policy can be reloaded.
constexpr size_t kLimit = 64 * 1024;
bool Valid(const Json& data) {
  if (!data.at("version").is_number_unsigned() || data.at("version") != 2 ||
      !Hex(Field(data, "owner")) || !data.at("enabled").is_boolean() ||
      !data.at("revision").is_number_unsigned() ||
      !data.at("bindings").is_object())
    return false;
  for (auto& b : data.at("bindings")) {
    const bool lan = Field(b, "scope") == "lan";
    const auto key = Field(b, "key");
    if (Field(b, "id").empty() || Field(b, "scope").empty() ||
        !b.at("key").is_string() || (lan && !Hex(Field(b, "pin"))) ||
        (!(lan && key.empty()) && !Hex(key)))
      return false;
  }
  return true;
}
}  // namespace

std::string Endpoint::Index() const {
  return Json::array({scope, id, address, port}).dump();
}

void Policy::Load(const std::filesystem::path& dir, const std::string& owner) {
  path_.clear();
  if (!Hex(owner)) return;
  try {
    private_file::EnsureDirectory(dir);
    auto path = dir / "power-policy.json";
    if (std::filesystem::symlink_status(path).type() !=
        std::filesystem::file_type::not_found) {
      if (std::filesystem::file_size(path) > kLimit) return;
      auto j = Json::parse(private_file::Read(path));
      // A v1 grant was limited to specific devices. Never interpret it as
      // consent to password-based access. Preserve outbound identity pins.
      if (Version(j, "version") && j.at("grants").is_array()) {
        j["version"] = 2u;
        j["enabled"] = false;
        j.erase("grants");
      }
      if (!Valid(j) || j.at("owner") != owner) return;
      data_ = std::move(j);
    } else {
      data_ = Json{{"version", 2u},
                   {"owner", owner},
                   {"revision", 0u},
                   {"enabled", false},
                   {"bindings", Json::object()}};
    }
    path_ = std::move(path);
  } catch (...) {
    path_.clear();
  }
}
bool Policy::Save(Json next) {
  if (!Ready()) return false;
  try {
    next["revision"] = Revision() + 1;
    if (!Valid(next) || !next.at("revision").get<uint64_t>()) return false;
    auto bytes = next.dump();
    if (bytes.size() > kLimit) return false;
    private_file::Write(path_, bytes);
    data_ = std::move(next);
    return true;
  } catch (...) {
    // Fail closed even if a revocation could not be persisted.
    path_.clear();
    return false;
  }
}
bool Policy::SetEnabled(bool enabled, bool local) {
  if (!Ready()) return false;
  if (enabled == Enabled()) return true;
  if (enabled && !local) return false;
  auto next = data_;
  next["enabled"] = enabled;
  return Save(std::move(next));
}
std::string Policy::Pin(const Endpoint& e) const {
  if (!Ready()) return {};
  auto& b = data_.at("bindings");
  auto it = b.find(e.Index());
  return it == b.end() ? "" : Field(*it, "pin");
}
std::string Policy::Binding(const Endpoint& e) const {
  if (!Ready()) return {};
  auto& b = data_.at("bindings");
  auto it = b.find(e.Index());
  return it == b.end() || (e.Lan() && (!Hex(e.pin) || e.pin != Pin(e)))
             ? ""
             : Field(*it, "key");
}
bool Policy::RememberPin(const Endpoint& e) {
  if (!Ready() || !e.Lan() || !Hex(e.pin)) return false;
  auto pin = Pin(e);
  return pin.empty() ? Store(e, {}) : pin == e.pin;
}
bool Policy::Bind(const Endpoint& e, const std::string& key) {
  if (!Ready() || !Hex(key) || key == Field(data_, "owner")) return false;
  const auto old = Binding(e);
  if (!old.empty()) return key == old;
  return Store(e, key);
}
bool Policy::Store(const Endpoint& e, const std::string& key) {
  if (e.id.empty() || e.scope.empty() ||
      (e.Lan() ? (!Hex(e.pin) || !e.port || e.scope != "lan" ||
                  (!Pin(e).empty() && Pin(e) != e.pin))
               : !Device(e.id)))
    return false;
  auto next = data_;
  auto& b = next["bindings"];
  b[e.Index()] = {
      {"id", e.id}, {"scope", e.scope}, {"pin", e.pin}, {"key", key}};
  return Save(std::move(next));
}
bool Policy::Forget(const std::string& id, const std::string& scope) {
  if (!Ready()) return false;
  auto next = data_;
  auto& b = next["bindings"];
  for (auto it = b.begin(); it != b.end();)
    if (it->at("id") == id && it->at("scope") == scope)
      it = b.erase(it);
    else
      ++it;
  return next == data_ || Save(std::move(next));
}
}  // namespace crossdesk::power
