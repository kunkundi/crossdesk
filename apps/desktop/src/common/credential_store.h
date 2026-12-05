/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CREDENTIAL_STORE_H_
#define _CREDENTIAL_STORE_H_

#include <openssl/crypto.h>

#include <string>

namespace crossdesk::credential_store {
enum class Purpose { Connection, WindowsUnlock };

struct Secret {
  std::string text;
  Secret() = default;
  Secret(const Secret&) = delete;
  Secret& operator=(const Secret&) = delete;
  ~Secret() { OPENSSL_cleanse(text.data(), text.size()); }
};

bool Available(Purpose purpose);
bool Load(Purpose purpose, const std::string& target, Secret& result);
bool Save(Purpose purpose, const std::string& target, const Secret& value);
// An already absent item counts as deleted.
bool Remove(Purpose purpose, const std::string& target);
}  // namespace crossdesk::credential_store

#endif
