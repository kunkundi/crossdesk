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
  bool FollowsController(const std::string &device, const std::string &display_key) const;
  bool Remember(const std::string &device,
                const DisplayResolutionPreference &preference, bool follow_controller = false);

private:
  mutable std::mutex mutex_;
  std::filesystem::path path_;
  struct Entry {
    DisplayResolutionPreference mode;
    bool follow_controller;
  };
  std::map<std::string, std::vector<Entry>> devices_;
};

} // namespace crossdesk

#endif
