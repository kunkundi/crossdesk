#include "runtime/display_resolution_restoration.h"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <stdexcept>

#include "common/private_file.h"
#include "rd_log.h"

namespace crossdesk {
namespace {

DisplayModeRecord::Mode ReadMode(const nlohmann::json& values) {
  if (!values.is_array() || values.empty() || values.size() > 16 ||
      !std::all_of(values.begin(), values.end(), [](const auto& v) { return v.is_number_unsigned(); }))
    throw std::runtime_error("Invalid display mode");
  return values.get<DisplayModeRecord::Mode>();
}

}  // namespace

void DisplayResolutionRestoration::Load(const std::filesystem::path& path, Recover recover) {
  path_ = path;
  recover_ = std::move(recover);
  try {
    if (!std::filesystem::exists(path_)) return;
    const auto doc = nlohmann::json::parse(private_file::Read(path_));
    const auto& displays = doc.at("displays");
    if (doc.at("version") != 1 || !displays.is_object() || displays.size() > kMaxResolutionDisplays)
      throw std::runtime_error("Invalid display recovery file");
    for (const auto& [key, value] : displays.items()) {
      if (key.empty() || key.size() > 1024 || key.find('\0') != std::string::npos)
        throw std::runtime_error("Invalid display identity");
      DisplayModeRecord record{ReadMode(value.at("original")), ReadMode(value.at("applied"))};
      if (value.contains("previous")) record.previous = ReadMode(value.at("previous"));
      const auto& screen = value.at("screen");
      if (!screen.is_array() || screen.size() != record.screen.size() ||
          !std::all_of(screen.begin(), screen.end(), [](const auto& v) {
            return v.is_number_unsigned() && v <= 65535;
          }))
        throw std::runtime_error("Invalid screen geometry");
      record.screen = screen.get<decltype(record.screen)>();
      records_.emplace(key, std::move(record));
    }
  } catch (const std::exception& error) {
    // An unreadable or newer journal may still be the only copy of the
    // original modes. Leave it intact and decline changes for this run.
    records_.clear();
    recover_ = {};
    LOG_WARN("Cannot read display recovery file: {}", error.what());
  }
}

bool DisplayResolutionRestoration::Save() {
  dirty_ = true;
  try {
    if (records_.empty()) {
      std::filesystem::remove(path_);
    } else {
      auto displays = nlohmann::json::object();
      for (const auto& [key, record] : records_) {
        auto& item = displays[key];
        item = {{"original", record.original}, {"applied", record.applied}, {"screen", record.screen}};
        if (!record.previous.empty()) item["previous"] = record.previous;
      }
      const auto text = nlohmann::json{{"version", 1}, {"displays", displays}}.dump();
      if (text.size() > 64 * 1024) throw std::runtime_error("Display recovery file too large");
      private_file::Write(path_, text);
    }
    dirty_ = false;
    return true;
  } catch (const std::exception& error) {
    LOG_WARN("Cannot update display recovery file: {}", error.what());
    return false;
  }
}

bool DisplayResolutionRestoration::Prepare(const std::string& key, DisplayModeRecord record) {
  if (!recover_ || key.empty() || key.size() > 1024 || key.find('\0') != std::string::npos)
    return false;
  const bool was_dirty = dirty_;
  const auto it = records_.find(key);
  if (it == records_.end()) {
    if (records_.size() >= kMaxResolutionDisplays) return false;
    records_.emplace(key, std::move(record));
    if (Save()) return true;
    records_.erase(key);
    dirty_ = was_dirty;
    return false;
  }
  // Between saving and switching, either the previous or the requested
  // mode may still be active. Retain the first baseline across all changes.
  auto& saved = it->second;
  auto old = saved;
  saved.previous = saved.Matches(record.original) ? record.original : DisplayModeRecord::Mode{};
  saved.applied = std::move(record.applied);
  if (Save()) return true;
  saved = std::move(old);
  dirty_ = was_dirty;
  return false;
}

void DisplayResolutionRestoration::Commit(const std::string& key) {
  auto it = records_.find(key);
  if (it != records_.end() && !it->second.previous.empty()) {
    it->second.previous.clear();
    Save();
  }
}

bool DisplayResolutionRestoration::RestoreOriginal(const std::string& key) {
  const auto it = originals_.find(key);
  if (it == originals_.end() || !it->second()) return false;
  originals_.erase(it);
  if (records_.erase(key)) Save();
  return true;
}

bool DisplayResolutionRestoration::RestoreAll() {
  // Live callbacks retain the exact native mode. Only orphaned entries need
  // to resolve the display again and check for intervening local changes.
  for (auto it = records_.begin(); it != records_.end();) {
    if (!originals_.count(it->first) && recover_(it->first, it->second)) {
      it = records_.erase(it);
      dirty_ = true;
    } else {
      ++it;
    }
  }
  for (auto it = originals_.begin(); it != originals_.end();) {
    if (it->second()) {
      if (records_.erase(it->first)) dirty_ = true;
      it = originals_.erase(it);
    } else {
      ++it;
    }
  }
  if (dirty_) Save();
  return Empty();
}

}  // namespace crossdesk
