/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_RESOLUTION_RESTORATION_H_
#define _DISPLAY_RESOLUTION_RESTORATION_H_

#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <utility>

#include <display_resolution.h>
#include "display_mode_record.h"

namespace crossdesk {

// Application-thread state. Each callback owns the original native display
// mode, so restoration does not depend on capture still running or slot order.
class DisplayResolutionRestoration {
public:
  using Restore = std::function<bool()>;
  using Recover = std::function<bool(const std::string&, const DisplayModeRecord&)>;

  bool Initialized() const { return !path_.empty(); }
  void Load(const std::filesystem::path& path, Recover recover);
  bool Prepare(const std::string& key, DisplayModeRecord record);

  template <typename Capture, typename Change>
  bool Apply(const std::string &key, Capture capture, Change change) {
    if (Initialized() && !recover_) return false;
    if (originals_.count(key)) {
      const bool accepted = change();
      auto it = records_.find(key);
      if (accepted && it != records_.end() && !it->second.previous.empty()) {
        it->second.previous.clear();
        Save();
      }
      return accepted;
    }
    // Do not overwrite an unresolved record from a previous process.
    if (records_.count(key) || originals_.size() >= kMaxResolutionDisplays)
      return false;
    auto restore = capture();
    if (!restore)
      return false;
    // Save before changing anything, including a failed change whose native
    // rollback might fail. Subsequent requests never replace this baseline.
    originals_.emplace(key, std::move(restore));
    const bool accepted = change();
    if (!accepted && originals_.at(key)()) {
      originals_.erase(key);
      if (records_.erase(key)) Save();
    }
    return accepted;
  }

  bool RestoreAll();
  bool Empty() const { return originals_.empty() && records_.empty() && !dirty_; }

private:
  bool Save();
  std::map<std::string, Restore> originals_;
  std::filesystem::path path_;
  Recover recover_;
  std::map<std::string, DisplayModeRecord> records_;
  bool dirty_ = false;
};

} // namespace crossdesk

#endif
