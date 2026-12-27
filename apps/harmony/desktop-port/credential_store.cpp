#include "credential_store.h"

#include <asset/asset_api.h>

#include <iterator>

#include "rd_log.h"

namespace crossdesk::credential_store {
namespace {
constexpr size_t kMaxAliasSize = 256;
constexpr size_t kMaxSecretSize = 1024;

std::string Alias(Purpose purpose, const std::string& target) {
  // Asset aliases are public metadata. Desktop targets already use opaque IDs.
  const std::string prefix = purpose == Purpose::Connection ? "connection/" : "unlock/";
  if (target.empty() || target.size() > kMaxAliasSize - prefix.size()) return {};
  return prefix + target;
}

Asset_Attr Bytes(Asset_Tag tag, const std::string& value) {
  return {tag, {.blob = {static_cast<uint32_t>(value.size()),
                         reinterpret_cast<uint8_t*>(const_cast<char*>(value.data()))}}};
}

struct AssetRead {
  Asset_ResultSet set{};
  Asset_Blob secret{};
  ~AssetRead() {
    if (secret.data) OPENSSL_cleanse(secret.data, secret.size);
    if (set.results) OH_Asset_FreeResultSet(&set);
  }
};
}  // namespace

bool Available(Purpose) { return true; }

bool Load(Purpose purpose, const std::string& target, Secret& result, bool* missing) {
  if (missing) *missing = false;
  const auto alias = Alias(purpose, target);
  if (alias.empty()) return false;
  const Asset_Attr query[] = {Bytes(ASSET_TAG_ALIAS, alias),
                              {ASSET_TAG_RETURN_TYPE, {.u32 = ASSET_RETURN_ALL}}};
  AssetRead read;
  const auto status = OH_Asset_Query(query, std::size(query), &read.set);
  if (status != ASSET_SUCCESS) {
    if (missing) *missing = status == ASSET_NOT_FOUND;
    if (status != ASSET_NOT_FOUND) LOG_WARN("OH_Asset_Query failed: error={}", status);
    return false;
  }
  if (read.set.count != 1 || !read.set.results) return false;
  const auto* attr = OH_Asset_ParseAttr(read.set.results, ASSET_TAG_SECRET);
  if (!attr) return false;
  read.secret = attr->value.blob;
  if (!read.secret.data || !read.secret.size || read.secret.size > kMaxSecretSize) return false;
  result.text.assign(reinterpret_cast<const char*>(read.secret.data), read.secret.size);
  return true;
}

bool Save(Purpose purpose, const std::string& target, const Secret& value) {
  const auto alias = Alias(purpose, target);
  if (alias.empty() || value.text.empty() || value.text.size() > kMaxSecretSize) return false;
  const Asset_Attr attributes[] = {
      Bytes(ASSET_TAG_ALIAS, alias),
      Bytes(ASSET_TAG_SECRET, value.text),
      {ASSET_TAG_ACCESSIBILITY, {.u32 = ASSET_ACCESSIBILITY_DEVICE_FIRST_UNLOCKED}},
      {ASSET_TAG_SYNC_TYPE, {.u32 = ASSET_SYNC_TYPE_NEVER}},
      {ASSET_TAG_CONFLICT_RESOLUTION, {.u32 = ASSET_CONFLICT_OVERWRITE}}};
  const auto status = OH_Asset_Add(attributes, std::size(attributes));
  if (status != ASSET_SUCCESS) LOG_WARN("OH_Asset_Add failed: error={}", status);
  return status == ASSET_SUCCESS;
}

bool Remove(Purpose purpose, const std::string& target) {
  const auto alias = Alias(purpose, target);
  if (alias.empty()) return false;
  const auto query = Bytes(ASSET_TAG_ALIAS, alias);
  const auto status = OH_Asset_Remove(&query, 1);
  if (status == ASSET_SUCCESS || status == ASSET_NOT_FOUND) return true;
  LOG_WARN("OH_Asset_Remove failed: error={}", status);
  return false;
}
}  // namespace crossdesk::credential_store
