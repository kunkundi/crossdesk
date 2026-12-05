/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _UNLOCK_EXCHANGE_H_
#define _UNLOCK_EXCHANGE_H_

#include <openssl/crypto.h>
#include <openssl/evp.h>

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace crossdesk::unlock {
using Clock = std::chrono::steady_clock;
struct Secret {
  std::string text;
  Secret() = default;
  Secret(const Secret&) = delete;
  Secret& operator=(const Secret&) = delete;
  ~Secret() { OPENSSL_cleanse(text.data(), text.size()); }
};
struct Offer {
  std::string nonce, host_key, recipient, sid;
  std::string Transcript(const std::string& route) const;
};
struct Recipient {
  std::shared_ptr<EVP_PKEY> key;
  std::string encoded;
};
Recipient Generate();
nlohmann::json Seal(const Offer&, const std::string& route, std::string_view password);
bool Open(const Recipient&, const Offer&, const std::string& route, const nlohmann::json& payload,
          Secret& result);
std::string VaultTarget(const Offer&, const std::string& device);
bool VaultAvailable();
void LoadPassword(const std::string& target, Secret& result);
bool SavePassword(const std::string& target, const Secret& value);
bool DeletePassword(const std::string& target);

enum class Step { idle, offered, loading, prompt, submitted, accepted, rejected, done };
struct Viewer {
  std::mutex mutex;
  Step step = Step::idle;
  Offer offer;
  std::string expected_nonce, route, target;
  std::shared_ptr<Secret> to_save;
  bool used_saved = false;
  Clock::time_point deadline{};
  std::string notice;
};
}  // namespace crossdesk::unlock

#endif
