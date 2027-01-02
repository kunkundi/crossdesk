#include "features/file_transfer/transfer_resume.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <fstream>
#include <iostream>

namespace {
using namespace crossdesk;
using namespace crossdesk::file_transfer;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

constexpr uint64_t kCut = 2 * kFileChunkSize;
constexpr uint64_t kTotal = 5 * kFileChunkSize + 17;
const auto now = Session::Clock::now();
const std::string name = "sample.bin";
const std::string peer = "device/controller/run-1";

void WriteSource(const fs::path& path) {
  std::string data(kTotal, '\0');
  for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<char>(i % 251);
  assert(std::ofstream(path, std::ios::binary).write(data.data(), data.size()));
}

void ChangeByte(const fs::path& path, uint64_t offset) {
  const auto timestamp = fs::last_write_time(path);
  std::fstream stream(path, std::ios::in | std::ios::out | std::ios::binary);
  stream.seekp(static_cast<std::streamoff>(offset));
  stream.put(static_cast<char>(255));
  stream.close();
  assert(stream);
  // Keep the name, size and timestamp unchanged. Only the digest can detect this.
  fs::last_write_time(path, timestamp);
}

ResumeJson Offer(const char* action, const std::string& token, uint32_t id,
                 const FileDigest& hash, uint64_t offset = 0) {
  auto message = ResumeMessage(action, token, id);
  message["digest"] = hash.full;
  message["total"] = hash.size;
  if (offset) {
    message["offset"] = offset;
    message["prefix"] = hash.prefix;
  }
  auto parsed = ResumeJson::parse(message.dump());
  assert(ValidResumeMessage(parsed));
  return parsed;
}

// Wire two real sessions together. Stop accepting data at a chunk boundary,
// then destroy both sessions to force the next attempt to use the cache.
struct Link {
  uint64_t next = 0, stop = kTotal;
  bool corrupt_last = false;
  unsigned verified = 0;
  Session sender, receiver;
  Link()
      : sender([this](const char*, const char* bytes, size_t size) {
          if (next == stop) return kRetryLater;
          FileChunkView chunk;
          assert(DecodeFileChunk(bytes, size, &chunk));
          assert(chunk.header.offset == next && (next == 0) == bool(chunk.header.flags & 1));
          next += chunk.payload_size;
          if (corrupt_last && next == kTotal) {
            std::vector<char> damaged(bytes, bytes + size);
            damaged.back() ^= 1;
            assert(!receiver.Receive(damaged.data(), size, now));
          } else {
            assert(receiver.Receive(bytes, size, now));
          }
          return 0;
        }, {}),
        receiver([this](const char*, const char* bytes, size_t size) {
          assert(size == 28);
          sender.Ack(bytes, size, now);
          return 0;
        }, {}) {}
  void Enable(Session::ResumeCallback retain = {}) {
    receiver.SetResumeCallbacks(std::move(retain), [this](const ResumePoint& point) {
      assert(!fs::exists(point.directory / point.name));
      ++verified;
      const auto hash = HashFile(point.partial);
      return hash && hash->size == point.total && hash->full == point.digest;
    });
  }
  void Send(const fs::path& source, uint32_t id, uint64_t offset = 0, bool negotiated = true) {
    next = offset;
    assert(sender.Start(source, name, now, id, offset, negotiated));
    while (sender.Sending() && next < stop) assert(sender.Pump(now));
    assert(next == stop);
  }
};

ResumeCache::Entry Interrupt(ResumeCache& cache, const fs::path& source,
                             const fs::path& destination, const std::string& remote = peer,
                             Session::Clock::time_point saved_at = now) {
  const auto hash = HashFile(source);
  assert(hash);
  const auto begin = Offer("begin", RandomToken(), 11, *hash);
  Link link;
  fs::path partial;
  link.Enable([&](const ResumePoint& point) {
    partial = point.partial;
    assert(point.offset == kCut && fs::file_size(partial) == kCut);
    return cache.Save({point, remote, {}, 41}, saved_at);
  });
  assert(link.receiver.ReserveDirectory(11, destination, name));
  assert(link.receiver.ExpectVerified(11, {begin.at("token"), begin.at("digest"), begin.at("total")}));
  link.stop = kCut;
  link.Send(source, 11);
  assert(link.sender.Snapshot().acknowledged == kCut);
  link.receiver.Interrupt();
  link.sender.Interrupt();
  auto entry = cache.Find(remote, begin.at("token"), saved_at);
  assert(entry && entry->Receiving() && !fs::exists(destination / name));
  assert(!partial.empty() && fs::exists(partial) == !entry->limit);
  return *entry;
}

void Reconnect(const fs::path& source, const fs::path& dir, bool corrupt) {
  ResumeCache cache;
  const auto saved = Interrupt(cache, source, dir);
  auto other = saved;
  other.peer = "device/controller/run-2";
  assert(!cache.Find(other.peer, saved.point.token, now));
  assert(!cache.Claim(other, now) && !cache.Take(other, now));
  cache.Discard(other.peer, saved.point.token);
  assert(!cache.Save(saved, now) && cache.Claim(saved, now));
  assert(!cache.Claim(saved, now));
  cache.Release(saved);
  assert(cache.Claim(saved, now));

  const auto hash = HashFile(source, saved.point.offset);
  assert(hash && hash->full == saved.point.digest);
  const auto message = Offer("continue", saved.point.token, 22, *hash, saved.point.offset);
  assert(MatchPrefix(saved.point, message.at("prefix"), {}));
  const auto claimed = cache.Take(saved, now);
  assert(claimed && !cache.Take(saved, now) && cache.List(peer, now).empty());

  Link link;
  link.Enable();
  link.corrupt_last = corrupt;
  assert(link.receiver.ResumeReceive(22, claimed->point, now));
  link.Send(source, 22, message.at("offset"));
  assert(link.verified == 1 && !fs::exists(saved.point.partial.parent_path()));
  if (corrupt) {
    assert(link.sender.Snapshot().status == Status::Failed);
    assert(fs::is_empty(dir));
  } else {
    assert(link.sender.Snapshot().status == Status::Completed);
    const auto result = HashFile(dir / name);
    assert(result && result->full == hash->full && result->size == kTotal);
  }
}

void ChangedFiles(const fs::path& source, const fs::path& dir) {
  ResumeCache cache;
  const auto damaged = Interrupt(cache, source, dir);
  const auto original = HashFile(source, kCut);
  assert(original && MatchPrefix(damaged.point, original->prefix, {}));
  assert(!MatchPrefix(damaged.point, original->prefix, [] { return true; }));
  ChangeByte(damaged.point.partial, 17);
  assert(!MatchPrefix(damaged.point, original->prefix, {}));
  cache.RestartOnly(damaged);
  assert(!cache.Take(damaged, now) && fs::is_empty(dir));

  const auto saved = Interrupt(cache, source, dir);
  ChangeByte(source, kCut + 9);
  const auto changed = HashFile(source, kCut);
  assert(changed && changed->full != saved.point.digest);
  // Even a matching prefix cannot authorize resuming a different source.
  assert(MatchPrefix(saved.point, changed->prefix, {}));
  cache.RestartOnly(saved);
  const auto restart = cache.Find(peer, saved.point.token, now);
  assert(restart && restart->restart && !restart->point.offset && fs::is_empty(dir));
  assert(!cache.Claim(saved, now) && cache.Claim(*restart, now) && cache.Take(*restart, now));
  const auto offer = Offer("restart", saved.point.token, 33, *changed);
  Link fresh;
  fresh.Enable();
  assert(fresh.receiver.ReserveVerified(33, dir, name,
      {offer.at("token"), offer.at("digest"), offer.at("total")}));
  fresh.Send(source, 33);
  assert(fresh.sender.Snapshot().status == Status::Completed);
  const auto result = HashFile(dir / name);
  assert(result && result->full == changed->full);
}

void Retention(const fs::path& source, const fs::path& dir) {
  static_assert(ResumeCache::kCapacity == 10ull * 1024 * 1024 * 1024);
  ResumeCache cache(kCut);
  const auto first = Interrupt(cache, source, dir / "first");
  const auto second = Interrupt(cache, source, dir / "second", "other");
  assert(second.restart && second.limit && !second.point.offset && second.point.partial.empty());
  assert(fs::is_empty(dir / "second") && fs::exists(first.point.partial));
  cache.Discard(peer, first.point.token);
  assert(fs::is_empty(dir / "first") && !cache.Find(peer, first.point.token, now));
  assert(cache.Find("other", second.point.token, now));

  const auto third = Interrupt(cache, source, dir / "third");
  assert(!third.limit && third.expires == now + 1h);
  cache.Expire(now + 1h - 1ms);
  assert(fs::exists(third.point.partial) && cache.Claim(third, now + 1h - 1ms));
  assert(!cache.Take(third, now + 1h) && !cache.Find(peer, third.point.token, now + 1h));
  cache.Expire(now + 1h);
  assert(fs::is_empty(dir / "third") && cache.List(peer, now).empty());
  const auto fourth = Interrupt(cache, source, dir / "fourth");
  assert(!fourth.restart);
  // A new interruption may arrive before the periodic expiry pass.
  const auto fifth = Interrupt(cache, source, dir / "fifth", "other", now + 1h);
  assert(!fifth.restart && fs::is_empty(dir / "fourth"));
  cache.Clear();
  assert(fs::is_empty(dir / "fifth") && fs::exists(source));
}

void Compatibility(const fs::path& source, const fs::path& dir) {
  Link legacy;
  legacy.Enable([](const auto&) { assert(false); return false; });
  assert(legacy.receiver.ReserveDirectory(44, dir, name));
  legacy.stop = kCut;
  legacy.Send(source, 44, 0, false);
  legacy.receiver.Interrupt();
  legacy.sender.Interrupt();
  assert(fs::is_empty(dir));
  Link fresh;
  assert(fresh.receiver.ReserveDirectory(45, dir, name));
  fresh.Send(source, 45, 0, false);
  assert(!fresh.verified && fresh.sender.Snapshot().status == Status::Completed);
  const auto result = HashFile(dir / name), original = HashFile(source, kCut);
  assert(result && original && result->full == original->full);

  const auto token = RandomToken();
  const auto message = Offer("continue", token, 46, *original, kCut);
  for (const auto& patch : {ResumeJson{{"offset", 0u}}, ResumeJson{{"offset", kTotal}},
                            ResumeJson{{"offset", -1}}, ResumeJson{{"file_id", 0u}},
                            ResumeJson{{"file_id", 1ull << 32}}, ResumeJson{{"prefix", "bad"}},
                            ResumeJson{{"token", ""}}, ResumeJson{{"digest", nullptr}},
                            ResumeJson{{"type", "other"}}, ResumeJson{{"version", 2}},
                            ResumeJson{{"action", "invalid"}}}) {
    auto invalid = message;
    invalid.update(patch);
    assert(!ValidResumeMessage(invalid));
  }
}
}  // namespace

int main() {
  const auto root = fs::canonical(fs::temp_directory_path()) / ("crossdesk-resume-cache-" + RandomToken());
  assert(fs::create_directory(root));
  const auto source = root / name;
  WriteSource(source);
  Reconnect(source, root / "resumed", false);
  Reconnect(source, root / "damaged", true);
  Retention(source, root / "cache");
  Compatibility(source, root / "legacy");
  ChangedFiles(source, root / "changed");
  fs::remove_all(root);
  std::cout << "PASS: resumed transfer, source and prefix checks, cache policy and legacy fallback\n";
}
