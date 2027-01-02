#include "transfer_resume.h"

namespace crossdesk::file_transfer {
namespace fs = std::filesystem;

void ResumeCache::Remove(const ResumePoint& point) {
  if (point.partial.empty()) return;
  std::error_code ec;
  const auto folder = point.partial.parent_path();
  if (point.partial.filename() != ".partial" || folder != point.directory / folder.filename() ||
      fs::canonical(point.directory, ec) != point.directory || ec ||
      !folder.filename().u8string().starts_with(u8".crossdesk-") ||
      !fs::is_directory(fs::symlink_status(point.directory, ec)) ||
      !fs::is_directory(fs::symlink_status(folder, ec))) return;
  fs::remove(point.partial, ec);
  fs::remove(folder, ec);
}

void ResumeCache::DropBytes(Entry& item) {
  if (!item.point.partial.empty()) {
    bytes_ -= item.point.offset;
    Remove(item.point);
    item.point.partial.clear();
  }
  item.point.offset = 0;
}

bool ResumeCache::Save(Entry item, Clock::time_point now) {
  Expire(now);
  if (item.peer.empty() || !item.row || item.point.token.empty()) return false;
  std::lock_guard lock(mutex_);
  const auto key = std::make_pair(item.peer, item.point.token);
  if (items_.size() >= 8192 || items_.count(key)) return false;
  if (!item.point.partial.empty()) {
    if (item.point.offset > capacity_ - bytes_) {
      item.limit = item.restart = true;
      item.point.partial.clear();
      item.point.offset = 0;
    } else {
      bytes_ += item.point.offset;
    }
  }
  item.expires = now + kLifetime;
  item.busy_until = {};
  const bool retained = !item.restart;
  items_.emplace(key, std::move(item));
  return retained;
}

std::optional<ResumeCache::Entry> ResumeCache::Find(const std::string& peer,
    const std::string& token, Clock::time_point now) {
  std::lock_guard lock(mutex_);
  auto it = items_.find({peer, token});
  if (it == items_.end() || it->second.expires <= now) return {};
  return it->second;
}

std::vector<ResumeCache::Entry> ResumeCache::List(const std::string& peer, Clock::time_point now) {
  std::vector<Entry> result;
  std::lock_guard lock(mutex_);
  for (const auto& [_, item] : items_)
    if (item.peer == peer && item.expires > now) result.push_back(item);
  return result;
}

bool ResumeCache::Claim(const Entry& item, Clock::time_point now) {
  std::lock_guard lock(mutex_);
  auto it = items_.find({item.peer, item.point.token});
  if (it == items_.end() || it->second.expires <= now || it->second.busy_until > now ||
      it->second.expires != item.expires || it->second.restart != item.restart) return false;
  it->second.busy_until = now + std::chrono::minutes(15);
  return true;
}

void ResumeCache::Release(const Entry& item) {
  std::lock_guard lock(mutex_);
  auto it = items_.find({item.peer, item.point.token});
  if (it != items_.end() && it->second.expires == item.expires)
    it->second.busy_until = {};
}

void ResumeCache::RestartOnly(const Entry& item, bool limit) {
  std::lock_guard lock(mutex_);
  auto it = items_.find({item.peer, item.point.token});
  if (it == items_.end() || it->second.expires != item.expires) return;
  DropBytes(it->second);
  it->second.restart = true;
  it->second.limit |= limit;
  it->second.busy_until = {};
}

std::optional<ResumeCache::Entry> ResumeCache::Take(const Entry& item, Clock::time_point now) {
  std::lock_guard lock(mutex_);
  auto it = items_.find({item.peer, item.point.token});
  if (it == items_.end() || it->second.expires <= now || it->second.expires != item.expires ||
      it->second.restart != item.restart) return {};
  if (!it->second.point.partial.empty()) bytes_ -= it->second.point.offset;
  auto result = std::move(it->second);
  items_.erase(it);
  return result;
}

void ResumeCache::Discard(const std::string& peer, const std::string& token) {
  std::lock_guard lock(mutex_);
  for (auto it = items_.begin(); it != items_.end();) {
    if (it->first.first == peer && (token.empty() || it->first.second == token)) {
      DropBytes(it->second);
      it = items_.erase(it);
    } else ++it;
  }
}

void ResumeCache::Expire(Clock::time_point now) {
  std::lock_guard lock(mutex_);
  for (auto it = items_.begin(); it != items_.end();) {
    if (it->second.expires <= now) {
      DropBytes(it->second);
      it = items_.erase(it);
    } else ++it;
  }
}

void ResumeCache::Clear() {
  std::lock_guard lock(mutex_);
  for (auto& [_, item] : items_) DropBytes(item);
  items_.clear();
}

ResumeJson ResumeMessage(const char* action, const std::string& token, uint32_t wire) {
  return {{"type", "file_browser"}, {"version", 1}, {"op", "file_resume"},
          {"action", action}, {"token", token}, {"file_id", wire}};
}

static bool HexString(const ResumeJson& value, size_t length) {
  if (!value.is_string()) return false;
  const auto& s = value.get_ref<const std::string&>();
  return s.size() == length && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

bool ValidResumeMessage(const ResumeJson& msg) {
  if (!msg.is_object() || msg.value("type", ResumeJson{}) != "file_browser" ||
      msg.value("version", ResumeJson{}) != 1 ||
      msg.value("op", ResumeJson{}) != "file_resume" ||
      !HexString(msg.value("token", ResumeJson{}), 32)) return false;
  const auto wire = msg.value("file_id", ResumeJson{});
  if (!wire.is_number_unsigned() || wire == 0 || wire > UINT32_MAX) return false;
  const auto action = msg.value("action", ResumeJson{});
  if (action == "begin" || action == "continue" || action == "restart") {
    const auto total = msg.value("total", ResumeJson{});
    if (!total.is_number_unsigned() || total.get<uint64_t>() > INT64_MAX ||
        !HexString(msg.value("digest", ResumeJson{}), 64)) return false;
    if (action == "continue") {
      const auto offset = msg.value("offset", ResumeJson{});
      if (!offset.is_number_unsigned() || offset == 0 || offset >= total ||
          !HexString(msg.value("prefix", ResumeJson{}), 64)) return false;
    }
    return true;
  }
  if (action == "reply") {
    const auto status = msg.value("status", ResumeJson{});
    return (status == "ok" || status == "changed" || status == "limit" ||
            status == "missing" || status == "busy") &&
           msg.value("offset", ResumeJson{}).is_number_unsigned();
  }
  return action == "query" || action == "request" || action == "request_restart" ||
         action == "discard" || action == "changed" || action == "busy";
}

bool MatchPrefix(const ResumePoint& point, const std::string& expected,
                 const std::function<bool()>& cancelled) {
  std::error_code ec;
  if (!point.offset || point.offset >= point.total || expected.empty() ||
      !fs::is_directory(fs::symlink_status(point.directory, ec)) ||
      !fs::is_directory(fs::symlink_status(point.partial.parent_path(), ec)) ||
      !fs::is_regular_file(fs::symlink_status(point.partial, ec)) ||
      fs::hard_link_count(point.partial, ec) != 1 ||
      fs::file_size(point.partial, ec) != point.offset || ec) return false;
  auto hash = HashFile(point.partial, 0, cancelled);
  return hash && hash->size == point.offset && hash->full == expected;
}
}  // namespace crossdesk::file_transfer
