/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _REMOTE_RESOLUTION_STORE_H_
#define _REMOTE_RESOLUTION_STORE_H_

#include <filesystem>
#include <map>
#include <mutex>

#include <display_resolution.h>

namespace crossdesk {

class RemoteResolutionStore {
public:
  bool Load(const std::filesystem::path &path);
  std::vector<DisplayResolutionPreference> Get(const std::string &device) const;
  bool AutoFitPrivacyDisplay(const std::string &device) const;
  DisplayResolution PrivacyDisplayTarget(const std::string &device, DisplayResolution monitor) const;
  bool FollowPrivacyDisplay(const std::string &device, const std::string &display_key);
  bool Remember(const std::string &device,
                const DisplayResolutionPreference &preference, bool fixed_privacy_mode = false);

private:
  using Preferences = std::map<std::string, std::vector<DisplayResolutionPreference>>;
  bool SaveLocked();
  bool dirty_ = false;
  std::map<std::string, std::string> manual_privacy_devices_;
  mutable std::mutex mutex_;
  std::filesystem::path path_;
  Preferences devices_;
};

} // namespace crossdesk

#endif
