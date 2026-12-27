/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-16
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _FILE_TRANSFER_CORE_H_
#define _FILE_TRANSFER_CORE_H_

#include <file_transfer_format.h>
#include <stream_names.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <type_traits>
#include <utility>

namespace crossdesk::file_transfer {

// Send callbacks may defer a chunk or an ACK until the next pump.
// Other nonzero results remain terminal.
inline constexpr int kRetryLater = 1;
inline constexpr size_t kLegacyWindow = 1024 * 1024;
inline constexpr size_t kLargeWindow = 6 * 1024 * 1024;
inline constexpr auto kDesktopTimeout = std::chrono::seconds(90);
inline constexpr char kIncomingLimitFailure[] = "incoming_limit";

// UI, RTC peers and platform permissions stay in the adapters. Only mobile
// adapters transfer ownership of disposable picker copies to this engine.
struct Options {
  bool remove_source = false;
  bool receive_subdirectory = false;
  size_t max_incoming = 0;
  // Both endpoints must opt in. Some adapters have small callback queues.
  bool large_window = false;
};

enum class Status { Idle, Sending, Completed, Failed, Cancelled };
struct SendState {
  uint32_t id = 0;
  uint64_t total = 0, acknowledged = 0;
  Status status = Status::Idle;
  const char* failure = "";
};

enum class ReceiveStatus { Receiving, Completed, Failed, Cancelled };
struct ReceiveState {
  uint32_t id = 0;
  std::string name;
  uint64_t total = 0, received = 0;
  ReceiveStatus status = ReceiveStatus::Receiving;
  const char* failure = "";
};

class Session {
 public:
  using Clock = std::chrono::steady_clock;
  using Send = std::function<int(const char*, const char*, size_t)>;
  // Progress callbacks must not reenter the session. Transport callbacks run
  // outside its mutex, allowing immediate/reentrant ACKs and concurrent peers.
  using Progress = std::function<void(const std::string&, double, bool,
                                      const std::string&)>;
  using ProgressWithId = std::function<void(uint32_t, const std::string&, double,
                                            bool, const std::string&)>;
  // Exact accepted bytes and terminal state, keyed by this peer's wire ID.
  using ReceiveProgress = std::function<void(const ReceiveState&)>;
  Session(Send send, Progress progress, Options options = {},
          ReceiveProgress receive_progress = {})
      : send_(std::move(send)), receive_progress_(std::move(receive_progress)), options_(options) {
    if (progress) {
      progress_ = [callback = std::move(progress)](uint32_t, const std::string& name,
                                                  double value, bool sending,
                                                  const std::string& path) {
        callback(name, value, sending, path);
      };
    }
  }
  // Keep {} and generic callbacks bound to the original four-argument API.
  template <typename Callback,
            std::enable_if_t<std::is_convertible_v<Callback, ProgressWithId> &&
                             !std::is_convertible_v<Callback, Progress>, int> = 0>
  Session(Send send, Callback progress, Options options = {})
      : send_(std::move(send)), progress_(std::move(progress)), options_(options) {}
  ~Session() { Clear(); }

  static bool IsSafeName(const std::string& name) { return SafeName(name) == name; }

  static uint32_t NextFileId() {
    static std::atomic<uint32_t> next{1};
    uint32_t id;
    do { id = next.fetch_add(1); } while (id == 0);
    return id;
  }
  void SetDirectory(std::filesystem::path directory) {
    std::lock_guard<std::mutex> lock(mutex_);
    directory_ = std::move(directory);
  }
  // A browser destination belongs to one wire ID, never to the whole peer.
  // Keep reservations until consumed: other queued files may take hours.
  bool ReserveDirectory(uint32_t id, const std::filesystem::path& directory, const std::string& name = {}) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closed_ || !id || incoming_.count(id) || cancelled_incoming_.count(id) ||
        destinations_.size() >= 8192)
      return false;
    return destinations_.emplace(id, Reservation{directory, name, {}}).second;
  }
  // Controller-initiated downloads use only the configured receive directory.
  // Register the whole prepare batch before acknowledging it to the sender.
  bool ReserveDownloads(const std::string& transfer, const std::map<uint32_t, std::string>& names) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closed_ || directory_.empty() || transfer.empty() || names.empty() ||
        destinations_.size() + names.size() > 8192) return false;
    for (const auto& [id, name] : names)
      if (!id || name.empty() || incoming_.count(id) || cancelled_incoming_.count(id) ||
          destinations_.count(id)) return false;
    for (const auto& [id, name] : names) {
      destinations_.emplace(id, Reservation{directory_, name, transfer});
      Notify(id, name, 0, false, "");
    }
    return true;
  }
  void FailDownload(const std::string& transfer, uint32_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (transfer.empty()) return;
    auto pending = destinations_.find(id);
    auto active = incoming_.find(id);
    if (pending != destinations_.end() &&
        (pending->second.transfer.empty() || pending->second.transfer == transfer)) {
      Notify(id, pending->second.name, -1, false, "");
      destinations_.erase(pending);
    } else if (active != incoming_.end() &&
               (active->second.transfer.empty() || active->second.transfer == transfer)) {
      NotifyReceive(id, active->second, ReceiveStatus::Failed, "remote_failed");
      Notify(id, active->second.name, -1, false, "");
      Remove(active->second);
      incoming_.erase(active);
    } else return;
    cancelled_incoming_[id] = Clock::now();
  }
  bool Start(const std::filesystem::path& path, const std::string& name,
             Clock::time_point now = Clock::now(), uint32_t id = 0) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closed_ || outgoing_ || !send_ || name.empty() || name.size() > UINT16_MAX) return false;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return false;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size > INT64_MAX) return false;
    Outgoing file;
    file.input.open(path, std::ios::binary);
    if (!file.input) return false;
    file.id = id ? id : NextFileId();
    file.name = name; file.path = path; file.total = size; file.updated = now;
    if (options_.large_window) file.window = 4 * kFileChunkSize;
    state_ = {file.id, size, 0, Status::Sending};
    outgoing_ = std::move(file);
    Notify(outgoing_->id, name, 0, true, "");
    return true;
  }

  // Bound each poll so mobile and UI callers can service other work.
  bool Pump(Clock::time_point now = Clock::now()) {
    std::vector<FileTransferAck> expired;
    std::map<uint32_t, PendingAck> retry;
    uint32_t id = 0;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (closed_) return false;
      retry.swap(pending_acks_);
      for (auto it = cancelled_incoming_.begin(); it != cancelled_incoming_.end();) {
        if (now - it->second >= timeout_) it = cancelled_incoming_.erase(it);
        else ++it;
      }
      for (auto it = incoming_.begin(); it != incoming_.end();) {
        if (now - it->second.updated < timeout_) { ++it; continue; }
        expired.push_back({kFileAckMagic, it->first, it->second.received, it->second.total, 2});
        cancelled_incoming_[it->first] = now;  // Ignore late data still draining from KCP.
        NotifyReceive(it->first, it->second, ReceiveStatus::Failed, "data_timeout");
        Notify(it->first, it->second.name, -1, false, "");
        Remove(it->second); it = incoming_.erase(it);
      }
      if (outgoing_ && now - outgoing_->updated >= timeout_) {
        state_.failure = "ack_timeout";
        FinishSend(false);
      }
      if (outgoing_) id = outgoing_->id;
    }
    for (const auto& [_, pending] : retry)
      if (now < pending.deadline) SendAck(pending.ack, pending.deadline);
    for (const auto& ack : expired) SendAck(ack, now + timeout_);
    bool sent = false;
    for (int i = 0; id && i < 8; ++i) {
      std::vector<char> chunk;
      {
        std::lock_guard lock(mutex_);
        if (!outgoing_ || outgoing_->id != id) break;
        chunk.swap(outgoing_->deferred);
        if (chunk.empty()) chunk = ReadChunkLocked(*outgoing_);
      }
      if (chunk.empty()) break;
      const int result = send_(kFileStream, chunk.data(), chunk.size());
      if (result != 0) {
        std::lock_guard lock(mutex_);
        if (outgoing_ && outgoing_->id == id) {
          if (result == kRetryLater) outgoing_->deferred = std::move(chunk);
          else {
            state_.failure = "transport";
            FinishSend(false);
          }
        }
        break;
      }
      sent = true;
    }
    return sent;
  }

  void Ack(const char* data, size_t size, Clock::time_point now = Clock::now()) {
    FileTransferAck ack{};
    if (!DecodeFileTransferAck(data, size, &ack)) return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!outgoing_ || ack.file_id != outgoing_->id) return;
    auto& file = *outgoing_;
    if (ack.total_size != file.total || ack.acked_offset > file.sent) return;
    if (ack.flags == kFileLargeWindowAck) {
      if (options_.large_window) file.max_window = kLargeWindow;
      return;
    }
    if (ack.flags & ~3u) return;
    if (ack.flags & 2) {
      state_.failure = ack.flags == kFileIncomingLimitAck ? kIncomingLimitFailure : "peer_rejected";
      FinishSend(false);
      return;
    }
    if (ack.flags & 1) {
      if (file.last && ack.acked_offset == file.total) {
        state_.acknowledged = file.total;
        FinishSend(true);
      }
      return;
    }
    if (ack.acked_offset <= file.acked) return;
    if (options_.large_window) {
      // Aim for about two delivery round trips in flight. Adjust one chunk
      // at a time, but drain the window promptly during KCP loss recovery.
      const auto gap = std::chrono::duration_cast<std::chrono::milliseconds>(now - file.updated);
      if (!file.acked) {
        file.horizon = std::clamp(gap * 2, std::chrono::milliseconds(100),
                                  std::chrono::milliseconds(1000));
      }
      const auto drain = gap * static_cast<int64_t>(file.window / kFileChunkSize);
      if (gap >= file.horizon * 2) {
        file.window = 2 * kFileChunkSize;
      } else if (drain < file.horizon) {
        file.window = (std::min<uint64_t>)(file.max_window, file.window + kFileChunkSize);
      } else if (drain > file.horizon * 2) {
        file.window = (std::max<uint64_t>)(2 * kFileChunkSize, file.window - kFileChunkSize);
      }
    }
    file.acked = ack.acked_offset; file.updated = now;
    state_.acknowledged = file.acked;
    Report(file.id, file.name, file.acked, file.total, true, file.percent);
  }

  bool Receive(const char* data, size_t size, Clock::time_point now = Clock::now()) {
    FileChunkView chunk;
    if (!DecodeFileChunk(data, size, &chunk)) return false;
    FileTransferAck ack;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (closed_) return false;
      ack = ReceiveLocked(chunk, size, now);
    }
    // Older senders ignore the capability ACK and still receive ordinary
    // progress. Older receivers never advertise, retaining the 1 MiB limit.
    if (options_.large_window && (chunk.header.flags & 1) &&
        ack.flags == 0 && ack.total_size > kLegacyWindow) {
      auto capacity = ack;
      capacity.flags = kFileLargeWindowAck;
      SendAck(capacity, now + timeout_);
    }
    SendAck(ack, now + timeout_);
    return (ack.flags & 2) == 0;
  }
  bool Sending() const { return Snapshot().status == Status::Sending; }
  bool HasPendingAck() const {
    std::lock_guard lock(mutex_);
    return !pending_acks_.empty();
  }
  SendState Snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
  }
  // Stop only the outgoing file. Keep the peer usable for subsequent sends.
  // The adapter calls this between pumps; late/reordered chunks are discarded
  // by the receiver's cancellation tombstone.
  bool CancelSend() {
    std::vector<char> packet;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!outgoing_) return false;
      packet = EncodeFileCancel(outgoing_->id, outgoing_->total);
      FinishSend(false, true);
    }
    if (send_) send_(kFileStream, packet.data(), packet.size());
    return true;
  }
  void CancelReceive(uint32_t id) {
    uint64_t total = 0;
    {
      std::lock_guard lock(mutex_);
      const auto found = incoming_.find(id);
      if (found != incoming_.end()) total = found->second.total;
    }
    const auto packet = EncodeFileCancel(id, total);
    Receive(packet.data(), packet.size());
  }
  // A cancelled connection cannot be restarted by a late data callback.
  void Cancel() {
    std::lock_guard<std::mutex> lock(mutex_);
    closed_ = true;
    if (outgoing_) {
      state_.failure = "disconnected";
      FinishSend(false);
    }
    for (const auto& [id, file] : incoming_)
      NotifyReceive(id, file, ReceiveStatus::Failed, "disconnected");
    Clear();
  }

 private:
  struct Outgoing {
    uint32_t id = 0;
    std::string name;
    std::filesystem::path path;
    std::ifstream input;
    std::vector<char> deferred;
    uint64_t total = 0, sent = 0, acked = 0;
    std::chrono::milliseconds horizon{100};
    uint64_t window = kLegacyWindow, max_window = kLegacyWindow;
    bool last = false;
    int percent = -1;
    Clock::time_point updated;
  };
  std::vector<char> ReadChunkLocked(Outgoing& file) {
    const uint64_t in_flight = file.sent - file.acked;
    if (file.last || in_flight >= file.window) return {};
    std::array<char, kFileChunkSize> payload;
    const auto size = static_cast<uint32_t>((std::min<uint64_t>)(
        {payload.size(), file.total - file.sent, file.window - in_flight}));
    if (size && !file.input.read(payload.data(), size)) {
      state_.failure = "read";
      FinishSend(false);
      return {};
    }
    const bool first = file.sent == 0;
    const bool last = file.sent + size == file.total;
    auto chunk = EncodeFileChunk(file.id, file.sent, file.total, payload.data(), size,
                                 first ? &file.name : nullptr, first, last);
    if (chunk.empty()) {
      state_.failure = "encode";
      FinishSend(false);
      return {};
    }
    // Reserve before calling transport: an ACK can arrive before Send returns.
    file.sent += size;
    file.last = last;
    return chunk;
  }
  struct Incoming {
    std::string name, expected_name, transfer;
    std::filesystem::path path, partial, folder, directory;
    // The stream may retain this storage until it closes, including after a move.
    std::unique_ptr<char[]> buffer;
    std::ofstream output;
    uint64_t write_offset = 0;
    uint64_t total = 0, received = 0;
    bool first = false, last = false;
    std::map<uint64_t, uint64_t> ranges;
    int percent = -1;
    Clock::time_point updated;
  };
  void NotifyReceive(uint32_t id, const Incoming& file, ReceiveStatus status, const char* failure = "") {
    if (receive_progress_)
      receive_progress_({id, file.name, file.total, file.received, status, failure});
  }
  FileTransferAck ReceiveLocked(const FileChunkView& chunk, size_t size, Clock::time_point now) {
    const auto& h = chunk.header;
    auto it = incoming_.find(h.file_id);
    if (h.flags == kFileCancelFlag) {
      const FileTransferAck ack{kFileAckMagic, h.file_id, 0, h.total_size, 2};
      if (size != sizeof(FileChunkHeader) || h.offset || h.name_len ||
          h.chunk_size || h.total_size > INT64_MAX ||
          (it != incoming_.end() && h.total_size != it->second.total))
        return ack;
      cancelled_incoming_[h.file_id] = now;
      const auto pending = destinations_.find(h.file_id);
      if (pending != destinations_.end()) {
        if (!pending->second.transfer.empty()) Notify(h.file_id, pending->second.name, -1, false, "");
        if (it == incoming_.end() && receive_progress_)
          receive_progress_({h.file_id, {}, h.total_size, 0, ReceiveStatus::Cancelled});
        destinations_.erase(pending);
      }
      if (it != incoming_.end()) {
        NotifyReceive(h.file_id, it->second, ReceiveStatus::Cancelled);
        Notify(it->first, it->second.name, -1, false, "");
        Remove(it->second);
        incoming_.erase(it);
      }
      return ack;
    }
    // KCP receive callbacks can be reordered. Do not recreate a cancelled
    // staging file or a second notification when an in-flight chunk arrives.
    if (cancelled_incoming_.count(h.file_id))
      return {kFileAckMagic, h.file_id, 0, h.total_size, 2};
    auto reject = [&](const char* failure = "invalid_chunk", uint32_t flags = 2) {
      destinations_.erase(h.file_id);
      if (it != incoming_.end()) {
        NotifyReceive(h.file_id, it->second, ReceiveStatus::Failed, failure);
        Notify(it->first, it->second.name, -1, false, ""); Remove(it->second); incoming_.erase(it);
      } else {
        if (receive_progress_)
          receive_progress_({h.file_id, SafeName(chunk.file_name), h.total_size,
                             0, ReceiveStatus::Failed, failure});
        Notify(h.file_id, SafeName(chunk.file_name), -1, false, "");
      }
      return FileTransferAck{kFileAckMagic, h.file_id, h.offset, h.total_size, flags};
    };
    const bool first = h.flags & 1, last = h.flags & 2;
    if ((h.flags & ~3u) || h.total_size > INT64_MAX || (first && h.offset != 0) ||
        chunk.payload_size > kFileChunkSize || size != sizeof(FileChunkHeader) + h.name_len + chunk.payload_size ||
        (!first && h.name_len) || (!chunk.payload_size && !last) ||
        last != (h.offset + chunk.payload_size == h.total_size))
      return reject();
    if (it == incoming_.end()) {
      if (options_.max_incoming && incoming_.size() >= options_.max_incoming)
        return reject(kIncomingLimitFailure, kFileIncomingLimitAck);
      Incoming file;
      file.name = SafeName(chunk.file_name); file.total = h.total_size;
      file.directory = directory_.empty() ? std::filesystem::path(".") : directory_;
      if (const auto destination = destinations_.find(h.file_id); destination != destinations_.end()) {
        file.expected_name = std::move(destination->second.name);
        file.transfer = std::move(destination->second.transfer);
        if (!first && !file.transfer.empty()) file.name = SafeName(file.expected_name);
        file.directory = std::move(destination->second.directory);
        destinations_.erase(destination);
      }
      std::error_code ec;
      std::filesystem::create_directories(file.directory, ec);
      if (ec || (directory_.empty() && options_.receive_subdirectory)) return reject("destination");
      // Reserve a unique staging directory even when two peers use the same ID.
      static std::atomic<uint64_t> serial{0};
      for (int attempt = 0; attempt < 100; ++attempt) {
        const auto token = std::to_string(h.file_id) + "-" +
            std::to_string(Clock::now().time_since_epoch().count()) + "-" + std::to_string(++serial);
        file.folder = file.directory / (options_.receive_subdirectory ? token : ".crossdesk-" + token);
        if (std::filesystem::create_directory(file.folder, ec)) break;
        if (ec || attempt == 99) return reject("staging_directory");
      }
      file.path = file.folder / NamePath(file.name);
      file.partial = file.folder / ".partial";
      constexpr size_t kWriteBuffer = 512 * 1024;
      if (incoming_.empty() && file.total >= kWriteBuffer) {
        file.buffer = std::make_unique<char[]>(kWriteBuffer);
        file.output.rdbuf()->pubsetbuf(file.buffer.get(), kWriteBuffer);
      }
      file.output.open(file.partial, std::ios::binary | std::ios::trunc);
      if (!file.output) { Remove(file); return reject("open"); }
      it = incoming_.emplace(h.file_id, std::move(file)).first;
    }
    auto& file = it->second;
    if (h.total_size != file.total || (first && file.first) ||
        !AddRange(file, h.offset, h.offset + chunk.payload_size)) return reject();
    if (first) {
      if (!file.expected_name.empty() && file.expected_name != chunk.file_name) return reject();
      file.first = true; file.name = SafeName(chunk.file_name);
      file.path = file.folder / NamePath(file.name);
    }
    file.last |= last;
    // KCP's RTP and timer callbacks can race: ACK only contiguous coverage.
    file.received = !file.ranges.empty() && file.ranges.begin()->first == 0 ? file.ranges.begin()->second : 0;
    const bool complete = file.first && file.last && file.received == file.total;
    if (h.offset != file.write_offset) file.output.seekp(static_cast<std::streamoff>(h.offset));
    file.output.write(chunk.payload, chunk.payload_size);
    file.write_offset = h.offset + chunk.payload_size;
    if (complete) { file.output.flush(); file.output.close(); }
    if (file.output.fail()) return reject("write");
    if (complete && !Publish(file)) return reject("publish");
    file.updated = now;
    const FileTransferAck ack{kFileAckMagic, h.file_id, file.received, file.total, complete ? 1u : 0u};
    NotifyReceive(h.file_id, file, complete ? ReceiveStatus::Completed : ReceiveStatus::Receiving);
    if (complete) {
      const auto path = file.path.u8string();
      Notify(h.file_id, file.name, 1, false, std::string(path.begin(), path.end()));
      incoming_.erase(it);
    } else Report(h.file_id, file.name, file.received, file.total, false, file.percent);
    return ack;
  }
  bool Publish(Incoming& file) {
    std::error_code ec;
    if (options_.receive_subdirectory) {
      std::filesystem::rename(file.partial, file.path, ec);
      return !ec;
    }
    // Preserve the desktop's flat destination and timestamp suffix on conflict.
    // Hard-link publication is atomic and never overwrites another peer's file.
    const auto original = NamePath(file.name);
    const auto stamp = std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    for (unsigned attempt = 0; attempt < 1000; ++attempt) {
      auto name = original;
      if (attempt) {
        name = original.stem(); name += "_" + stamp;
        if (attempt > 1) name += "_" + std::to_string(attempt);
        name += original.extension();
      }
      file.path = file.directory / name;
      ec.clear();
      std::filesystem::create_hard_link(file.partial, file.path, ec);
      if (!ec) { Remove(file); return true; }
      if (ec == std::errc::file_exists) continue;
      // Some public folder providers disallow links. Exclusively create the
      // destination so a failed copy can remove only the file we just created.
#if defined(_WIN32)
      std::FILE* output = _wfopen(file.path.c_str(), L"wbx");
#else
      std::FILE* output = std::fopen(file.path.c_str(), "wbx");
#endif
      if (!output) {
        if (errno == EEXIST) continue;
        return false;
      }
      std::ifstream input(file.partial, std::ios::binary);
      bool ok = input.is_open();
      std::array<char, kFileChunkSize> buffer{};
      while (ok && input) {
        input.read(buffer.data(), buffer.size());
        const auto count = static_cast<size_t>(input.gcount());
        if (count && std::fwrite(buffer.data(), 1, count, output) != count) ok = false;
      }
      ok = ok && input.eof() && !input.bad();
      input.close();
      if (std::fclose(output) != 0) ok = false;
      if (!ok) { std::filesystem::remove(file.path, ec); return false; }
      Remove(file); return true;
    }
    return false;
  }
  static bool AddRange(Incoming& file, uint64_t start, uint64_t end) {
    if (start == end) return true;
    auto next = file.ranges.lower_bound(start);
    if (next != file.ranges.end() && next->first < end) return false;
    if (next != file.ranges.begin()) {
      auto previous = std::prev(next);
      if (previous->second > start) return false;
      if (previous->second == start) { start = previous->first; file.ranges.erase(previous); }
    }
    if (next != file.ranges.end() && next->first == end) { end = next->second; file.ranges.erase(next); }
    file.ranges.emplace(start, end);
    return file.ranges.size() <= 1024;
  }
  static std::filesystem::path NamePath(const std::string& name) {
#if defined(__cpp_char8_t)
    return std::filesystem::path(std::u8string(name.begin(), name.end()));
#else
    return std::filesystem::u8path(name);
#endif
  }
  static bool ValidUtf8(const std::string& text) {
    for (std::size_t i = 0; i < text.size();) {
      const auto first = static_cast<unsigned char>(text[i]);
      if (first < 0x80) {
        ++i;
        continue;
      }
      std::size_t extra = 0;
      uint32_t code = 0;
      if (first >= 0xc2 && first <= 0xdf) {
        extra = 1;
        code = first & 0x1f;
      } else if (first >= 0xe0 && first <= 0xef) {
        extra = 2;
        code = first & 0x0f;
      } else if (first >= 0xf0 && first <= 0xf4) {
        extra = 3;
        code = first & 0x07;
      } else {
        return false;
      }
      if (i + extra >= text.size()) return false;
      for (std::size_t j = 1; j <= extra; ++j) {
        const auto next = static_cast<unsigned char>(text[i + j]);
        if ((next & 0xc0) != 0x80) return false;
        code = (code << 6) | (next & 0x3f);
      }
      const uint32_t minimum =
          extra == 1 ? 0x80u : extra == 2 ? 0x800u : 0x10000u;
      if (code < minimum || code > 0x10ffff ||
          (code >= 0xd800 && code <= 0xdfff))
        return false;
      i += extra + 1;
    }
    return true;
  }
  static std::string SafeName(std::string name) {
    const auto slash = name.find_last_of("/\\");
    if (slash != std::string::npos) name.erase(0, slash + 1);
    // Windows turns these names into DOS devices even when they are opened
    // through a directory path. Never hand one to std::filesystem.
    if (IsDosDeviceName(name)) return "received_file";
    for (auto& ch : name)
      if (static_cast<unsigned char>(ch) < 32 || std::string(":*?\"<>|").find(ch) != std::string::npos) ch = '_';
    while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.pop_back();
    // Peer names are arbitrary bytes, but std::filesystem path conversion
    // rejects invalid UTF-8 on Windows. Use the existing safe placeholder
    // instead of letting the exception escape the data callback.
    if (name.empty() || name == ".partial" || name.size() > 240 ||
        !ValidUtf8(name))
      return "received_file";
    return name;
  }
  static bool IsDosDeviceName(const std::string& name) {
    auto base = name.substr(0, name.find('.'));
    while (!base.empty() && base.back() == ' ') base.pop_back();
    for (char& ch : base) {
      if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    }
    if (base == "CON" || base == "PRN" || base == "AUX" || base == "NUL" ||
        base == "CONIN$" || base == "CONOUT$")
      return true;
    if (base.compare(0, 3, "COM") != 0 && base.compare(0, 3, "LPT") != 0)
      return false;
    const auto digit = base.substr(3);
    // Windows also recognizes superscript 1, 2 and 3, encoded here in UTF-8.
    return (digit.size() == 1 && digit[0] >= '1' && digit[0] <= '9') ||
           digit == "\xC2\xB9" || digit == "\xC2\xB2" || digit == "\xC2\xB3";
  }
  static void Remove(Incoming& file) {
    if (file.output.is_open()) file.output.close();
    std::error_code ec;
    std::filesystem::remove(file.partial, ec);
    std::filesystem::remove(file.folder, ec);
  }
  struct PendingAck {
    FileTransferAck ack;
    Clock::time_point deadline;
  };
  void SendAck(const FileTransferAck& ack, Clock::time_point deadline) {
    if (!send_) return;
    const auto packet = EncodeFileTransferAck(ack);
    const int result = send_(kFileFeedbackStream, packet.data(), packet.size());
    if (ack.flags == kFileLargeWindowAck) return;
    // ACKs are cumulative. A terminal ACK must survive removal of the file
    // and a concurrent retry of an older progress ACK.
    std::lock_guard lock(mutex_);
    if (closed_) return;
    auto it = pending_acks_.find(ack.file_id);
    if (it != pending_acks_.end() &&
        (it->second.ack.flags > ack.flags ||
         (it->second.ack.flags == ack.flags && it->second.ack.acked_offset > ack.acked_offset))) return;
    if (result == kRetryLater) {
      if (it != pending_acks_.end() || pending_acks_.size() < 8192)
        pending_acks_.insert_or_assign(ack.file_id, PendingAck{ack, deadline});
    } else if (it != pending_acks_.end()) pending_acks_.erase(it);
  }
  void Notify(uint32_t id, const std::string& name, double value, bool sending,
              const std::string& path) {
    if (progress_) progress_(id, name, value, sending, path);
  }
  void Report(uint32_t id, const std::string& name, uint64_t offset, uint64_t total,
              bool sending, int& previous) {
    const double progress = total ? static_cast<double>(offset) / total : 0;
    const int percent = static_cast<int>(progress * 100);
    if (percent != previous) { previous = percent; Notify(id, name, (std::min)(progress, .99), sending, ""); }
  }
  void RemoveSource() {
    outgoing_->input.close();
    if (options_.remove_source) {
      std::error_code ec;
      std::filesystem::remove(outgoing_->path, ec);
    }
    outgoing_.reset();
  }
  void FinishSend(bool success, bool cancelled = false) {
    state_.status = success ? Status::Completed
        : cancelled ? Status::Cancelled : Status::Failed;
    Notify(outgoing_->id, outgoing_->name, success ? 1 : -1, true, "");
    RemoveSource();
  }
  void Clear() {
    if (outgoing_) RemoveSource();
    for (auto& entry : incoming_) Remove(entry.second);
    incoming_.clear();
    cancelled_incoming_.clear();
    destinations_.clear();
    pending_acks_.clear();
  }
  mutable std::mutex mutex_;
  Send send_;
  ProgressWithId progress_;
  ReceiveProgress receive_progress_;
  Options options_;
  const std::chrono::seconds timeout_ = options_.large_window ? kDesktopTimeout : std::chrono::seconds(30);
  bool closed_ = false;
  SendState state_;
  std::filesystem::path directory_;
  std::optional<Outgoing> outgoing_;
  std::map<uint32_t, Incoming> incoming_;
  struct Reservation { std::filesystem::path directory; std::string name, transfer; };
  std::map<uint32_t, Reservation> destinations_;
  std::map<uint32_t, PendingAck> pending_acks_;
  std::map<uint32_t, Clock::time_point> cancelled_incoming_;
};

}  // namespace crossdesk::file_transfer

#endif
