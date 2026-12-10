#ifndef CROSSDESK_SERVER_IDENTITY_STORE_H_
#define CROSSDESK_SERVER_IDENTITY_STORE_H_

#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <utility>

namespace crossdesk {

// Keys are canonical signaling endpoints, including the WebSocket route.
class ServerIdentityStore {
 public:
  static constexpr const char* kFile = "server_identities.json";

  static bool ValidIdentity(const std::string& identity) {
    return identity.size() == 16 && identity[9] == '@' &&
        identity.substr(0, 9).find_first_not_of("0123456789") == std::string::npos &&
        identity.find('\0') == std::string::npos;
  }

  explicit ServerIdentityStore(const nlohmann::json& data =
      {{"version", 1}, {"identities", nlohmann::json::object()}}) : data_(data) {
    if (!data_.is_object() || data_.value("version", 0) != 1 ||
        !data_.at("identities").is_object())
      throw std::runtime_error("Invalid server identity store; existing data was kept");
    for (const auto& item : data_.at("identities").items()) {
      if (item.key().empty() || !item.value().is_string() ||
          !ValidIdentity(item.value().get<std::string>()))
        throw std::runtime_error("Invalid server identity entry; existing data was kept");
    }
    if (data_.contains("unscoped_identity") &&
        (!data_.at("unscoped_identity").is_string() ||
         (!LegacyIdentity().empty() && !ValidIdentity(LegacyIdentity()))))
      throw std::runtime_error("Invalid legacy identity; existing data was kept");
    if (data_.contains("legacy_server") &&
        (LegacyIdentity().empty() || !data_.at("legacy_server").is_string() ||
         data_.at("legacy_server").get<std::string>().empty()))
      throw std::runtime_error("Invalid legacy server decision");
    if (data_.contains("legacy_choices")) {
      if (LegacyIdentity().empty() || !data_.at("legacy_choices").is_object())
        throw std::runtime_error("Invalid legacy identity choices");
      for (const auto& item : data_.at("legacy_choices").items())
        if (item.key().empty() || !item.value().is_string() ||
            (item.value() != "reuse" && item.value() != "new"))
          throw std::runtime_error("Invalid legacy identity choice");
    }
    if (data_.dump().size() > 64 * 1024)
      throw std::runtime_error("Server identity store is too large");
  }

  std::string Get(const std::string& endpoint) const {
    return data_.at("identities").value(endpoint, std::string{});
  }
  std::string LegacyIdentity() const {
    return data_.value("unscoped_identity", std::string{});
  }
  bool RequiresLegacyConfirmation(const std::string& endpoint) const {
    return Get(endpoint).empty() && !LegacyIdentity().empty() &&
        !data_.contains("legacy_server") &&
        !data_.value("legacy_choices", nlohmann::json::object()).contains(endpoint);
  }
  std::string LoginIdentity(const std::string& endpoint) const {
    const auto known = Get(endpoint);
    if (!known.empty()) return known;
    if (data_.contains("legacy_server")) return {};
    const auto choices = data_.value("legacy_choices", nlohmann::json::object());
    return choices.value(endpoint, std::string{}) == "reuse" ? LegacyIdentity() : std::string{};
  }
  void ChooseLegacy(const std::string& endpoint, bool reuse) {
    if (endpoint.empty() || LegacyIdentity().empty() || !Get(endpoint).empty() ||
        data_.contains("legacy_server"))
      throw std::runtime_error("Legacy identity decision no longer matches this server");
    auto next = data_;
    next["legacy_choices"][endpoint] = reuse ? "reuse" : "new";
    ServerIdentityStore checked(next);
    data_ = std::move(checked.data_);
  }
  void Put(const std::string& endpoint, const std::string& identity) {
    if (endpoint.empty() || !ValidIdentity(identity))
      throw std::runtime_error("Invalid server identity");
    auto next = data_;
    const auto choices = data_.value("legacy_choices", nlohmann::json::object());
    if (choices.value(endpoint, std::string{}) == "reuse") {
      if (identity.substr(0, 9) != LegacyIdentity().substr(0, 9))
        throw std::runtime_error("Server returned a different legacy device ID");
      next["legacy_server"] = endpoint;
      // An authenticated binding supersedes any earlier unconfirmed choices.
      next.erase("legacy_choices");
    } else if (next.contains("legacy_choices")) {
      next["legacy_choices"].erase(endpoint);
    }
    next["identities"][endpoint] = identity;
    if (next.dump().size() > 64 * 1024)
      throw std::runtime_error("Server identity store is full; existing data was kept");
    data_ = std::move(next);
  }
  void PreserveLegacy(const std::string& identity) {
    // Old caches cannot prove which server issued this credential.
    if (!identity.empty()) {
      if (!ValidIdentity(identity)) throw std::runtime_error("Invalid legacy identity");
      data_["unscoped_identity"] = identity;
    }
  }
  const nlohmann::json& Data() const { return data_; }

 private:
  nlohmann::json data_;
};
}  // namespace crossdesk
#endif
