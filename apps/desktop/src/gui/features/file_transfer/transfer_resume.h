#ifndef CROSSDESK_TRANSFER_RESUME_H_
#define CROSSDESK_TRANSFER_RESUME_H_

#include <file_transfer_core.h>
#include <nlohmann/json.hpp>

#include "file_digest.h"

namespace crossdesk::file_transfer {

// Only the desktop owns suspended files. No path or authorization is restored
// from disk, and no path in a resume message is used to open a file.
class ResumeCache {
 public:
  using Clock = Session::Clock;
  static constexpr uint64_t kCapacity = 10ull << 30;
  static constexpr auto kLifetime = std::chrono::hours(1);
  struct Entry {
    ResumePoint point;
    std::string peer;  // authorized device, role and process instance
    std::filesystem::path source;  // empty on receiver
    uint32_t row = 0;
    bool restart = false, limit = false;
    Clock::time_point expires{}, busy_until{};
    bool Receiving() const { return source.empty(); }
  };
  explicit ResumeCache(uint64_t capacity = kCapacity) : capacity_(capacity) {}
  ~ResumeCache() { Clear(); }
  // The caller still owns the partial if false. Keep a restart-only action
  // when the data doesn't fit. Never evict another user's pending transfer.
  bool Save(Entry item, Clock::time_point now = Clock::now());
  std::optional<Entry> Find(const std::string& peer, const std::string& token,
                            Clock::time_point now = Clock::now());
  std::vector<Entry> List(const std::string& peer, Clock::time_point now = Clock::now());
  bool Claim(const Entry& item, Clock::time_point now = Clock::now());
  void Release(const Entry& item);
  void RestartOnly(const Entry& item, bool limit = false);
  // Take returns exclusive ownership to the active transfer.
  std::optional<Entry> Take(const Entry& item, Clock::time_point now = Clock::now());
  void Discard(const std::string& peer, const std::string& token = {});
  void Expire(Clock::time_point now = Clock::now());
  void Clear();
  static void Remove(const ResumePoint& point);

 private:
  std::mutex mutex_;
  std::map<std::pair<std::string, std::string>, Entry> items_;
  const uint64_t capacity_;
  uint64_t bytes_ = 0;
  void DropBytes(Entry& item);
};

// Same reliable control stream as the file browser. Old peers never opt in.
// The original fixed-size chunk and feedback layouts stay unchanged.
using ResumeJson = nlohmann::json;
ResumeJson ResumeMessage(const char* action, const std::string& token, uint32_t wire);
bool ValidResumeMessage(const ResumeJson& message);
bool MatchPrefix(const ResumePoint& point, const std::string& expected,
                 const std::function<bool()>& cancelled);
}  // namespace crossdesk::file_transfer
#endif
