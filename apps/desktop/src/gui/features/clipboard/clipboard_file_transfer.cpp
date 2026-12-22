#include "clipboard_file_transfer.h"

#include <nlohmann/json.hpp>
#include <random>
#include <set>
#ifdef _WIN32
#include <windows.h>
#endif

#include "filesystem_utf8.h"
#include "rd_log.h"

namespace crossdesk {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
// Version 2 offers are deliberately distinct from the eager-transfer protocol.
constexpr uint8_t kOffer = 8, kReady = 2, kChunk = kClipboardFileChunk, kAck = 4, kCancel = 5, kReject = 6;
constexpr uint8_t kApplied = 7, kFailed = 9, kTreeOffer = 10;
// Optional image offer extension. Publication precedes any content request.
// kApplied still means the entire transfer completed.
constexpr uint8_t kPublished = 11, kPrefetch = 12;
// Optional desktop shortcut handshake. The payload identifies the individual
// key press, while the header still identifies the original file offer.
constexpr uint8_t kPreparePaste = 13, kPasteReady = 14, kPasteRejected = 15;
constexpr size_t kHeader = 5, kMaxFiles = 128, kMaxEntries = 1024, kMaxDepth = 32, kMaxOffer = 60000;
constexpr auto kTimeout = file_transfer::kDesktopTimeout;
namespace fs = std::filesystem;

bool Linked(const fs::path& path) {
#ifdef _WIN32
  const auto attributes = GetFileAttributesW(path.c_str());
  return attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
#else
  std::error_code ec;
  return fs::is_symlink(fs::symlink_status(path, ec)) || ec;
#endif
}

std::filesystem::path MakeCache() {
  std::error_code ec;
  const auto temp = std::filesystem::temp_directory_path(ec);
  if (ec) return {};
  std::random_device random;
  for (int attempt = 0; attempt < 20; ++attempt) {
    auto path = temp / ("crossdesk-clipboard-" + std::to_string(random()) +
                       "-" + std::to_string(random()));
    if (!std::filesystem::create_directory(path, ec)) continue;
    std::filesystem::permissions(path, std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace, ec);
    if (!ec) return path;
    std::filesystem::remove(path, ec);
  }
  return {};
}
}  // namespace

ClipboardFileTransfer::ClipboardFileTransfer(Send send, Begin begin, Offer offer,
                                             Progress progress, OnReceiveProgress receive_progress,
                                             bool folders)
    : send_(std::move(send)), begin_(std::move(begin)), offer_(std::move(offer)),
      progress_(std::move(progress)), receive_progress_(std::move(receive_progress)), folders_(folders) {
  worker_ = std::thread([this] { Run(); });
}

ClipboardFileTransfer::~ClipboardFileTransfer() { Stop(); }

bool ClipboardFileTransfer::IsRevocation(const std::string& packet) {
  return packet.size() == kHeader && (packet[0] == kCancel || packet[0] == kReject);
}

std::string ClipboardFileTransfer::RelayFailure(const char* data, size_t size) {
  if (!data || size < kHeader) return {};
  if (data[0] == kPreparePaste && size == kHeader + 4) {
    std::string reply(data, size);
    reply[0] = kPasteRejected;
    return reply;
  }
  std::string reply(data, kHeader);
  switch (static_cast<uint8_t>(data[0])) {
    case kOffer:
    case kTreeOffer:
    case kPrefetch:
    case kChunk:
      reply[0] = kReject;
      break;
    case kReady:
    case kAck:
      reply[0] = kFailed;
      break;
    default: return {};
  }
  return reply;
}

void ClipboardFileTransfer::Revoke() {
  std::lock_guard lock(mutex_);
  if (stopping_) return;
  RevokeLocked();
}

void ClipboardFileTransfer::RevokeLocked() {
  ++generation_;
  current_receive_token_ = 0;
  if (copy_ && copy_->receipt) copy_->receipt->state = ImageReceipt::State::Rejected;
  copy_.reset();
  if (requested_paste_) requested_paste_->state = ClipboardWriteReceipt::State::Rejected;
  requested_paste_.reset();
  incoming_paste_.reset();
  file_revision_ = 0;
  published_ = 0;
  packets_.clear();
  queued_bytes_ = 0;
  paste_ = 0;
  wake_.notify_all();
}

void ClipboardFileTransfer::Stop() {
  std::lock_guard stop_lock(stop_mutex_);
  {
    std::lock_guard lock(mutex_);
    stopping_ = true;
    RevokeLocked();
  }
  wake_.notify_all();
  if (worker_.joinable()) worker_.join();
}

std::shared_ptr<ClipboardFileTransfer::ImageReceipt> ClipboardFileTransfer::Copy(
    std::vector<std::string> paths, ClipboardImage image, uint64_t revision) {
  std::lock_guard lock(mutex_);
  if (stopping_) return {};
  if (copy_ && copy_->receipt) copy_->receipt->state = ImageReceipt::State::Rejected;
  const auto token = file_transfer::Session::NextFileId();
  if (requested_paste_) requested_paste_->state = ClipboardWriteReceipt::State::Rejected;
  requested_paste_.reset();
  file_revision_ = !image && !paths.empty() ? revision : 0;
  file_token_ = token;
  auto receipt = image && revision ? std::make_shared<ImageReceipt>(token, revision) : nullptr;
  copy_ = LocalCopy{std::move(paths), std::move(image), receipt, token};
  wake_.notify_all();
  return receipt;
}

std::shared_ptr<ClipboardWriteReceipt> ClipboardFileTransfer::PrepareFilePaste(uint64_t revision) {
  std::lock_guard lock(mutex_);
  if (stopping_ || !revision || revision != file_revision_) return {};
  requested_paste_ = std::make_shared<FilePaste>(file_token_, file_transfer::Session::NextFileId(), revision);
  wake_.notify_all();
  return requested_paste_;
}

std::shared_ptr<ClipboardWriteReceipt> ClipboardFileTransfer::IncomingFilePaste(uint32_t token) {
  std::lock_guard lock(mutex_);
  return incoming_paste_ && incoming_paste_->token == token ? incoming_paste_ : nullptr;
}

void ClipboardFileTransfer::Published(uint32_t token) {
  std::lock_guard lock(mutex_);
  if (stopping_ || !Current(token)) return;
  published_ = token;
  wake_.notify_all();
}

void ClipboardFileTransfer::Receive(const char* data, size_t size) {
  if (!data || size < kHeader || size > kFileChunkSize + 1024) return;
  std::lock_guard lock(mutex_);
  if (stopping_) return;
  // A full window fits with room for headers and reverse-direction feedback.
  // Withdraw the current transfers on overload instead of losing a wire chunk.
  if (queued_bytes_ + size > 8 * 1024 * 1024 || packets_.size() >= 256) {
    RevokeLocked();
    if (data[0] != kOffer && data[0] != kTreeOffer) return;
  }
  packets_.emplace_back(data, size);
  queued_bytes_ += size;
  wake_.notify_all();
}

void ClipboardFileTransfer::Paste(uint32_t token) {
  std::lock_guard lock(mutex_);
  if (stopping_ || !Current(token)) return;
  paste_ = token;
  wake_.notify_all();
}

void ClipboardFileTransfer::CancelReceive(uint32_t token) {
  // Invalidate immediately so a cancelled offer cannot start a queued paste.
  auto expected = token;
  current_receive_token_.compare_exchange_strong(expected, 0);
  std::lock_guard lock(mutex_);
  if (stopping_ || cancellations_.size() >= 128) return;
  cancellations_.push_back(token);
  wake_.notify_all();
}

int ClipboardFileTransfer::SendPacket(uint8_t type, uint32_t token, const char* data, size_t size) {
  if (worker_generation_.load() != generation_.load() && type != kCancel && type != kReject)
    return -1;
  std::string packet(kHeader, '\0');
  packet[0] = static_cast<char>(type);
  for (int i = 0; i < 4; ++i) packet[i + 1] = static_cast<char>(token >> (i * 8));
  if (size) packet.append(data, size);
  return send_(packet);
}

void ClipboardFileTransfer::ResetOutgoing(file_transfer::Status status) {
  outgoing_.reset();
  image_cache_.reset();
  if (image_receipt_) {
    image_receipt_->state = ImageReceipt::State::Rejected;
    image_receipt_.reset();
  }
  pending_offer_.clear();
  for (const auto& item : items_)
    if (progress_ && item.status != file_transfer::Status::Completed)
      progress_(item.id, item.name, item.size, 0, status);
  items_.clear(); next_ = 0; ready_ = false; applied_ = false; send_token_ = 0;
}

void ClipboardFileTransfer::ResetIncoming() {
  pending_ready_ = false;
  incoming_.reset(); files_.reset(); expected_.clear(); received_.clear();
  received_bytes_.clear();
  receive_token_ = 0;
}

void ClipboardFileTransfer::FinishReceive(file_transfer::ReceiveStatus status) {
  if (status != file_transfer::ReceiveStatus::Completed && offered_) offered_->Cancel();
  if (!receiving_) return;
  receiving_->status = status;
  if (status != file_transfer::ReceiveStatus::Completed) {
    auto expected = receiving_->token;
    current_receive_token_.compare_exchange_strong(expected, 0);
  }
  if (receive_progress_) receive_progress_(*receiving_);
  receiving_.reset();
}

void ClipboardFileTransfer::StartCopy(LocalCopy copy) {
  if (offered_send_token_) SendPacket(kCancel, offered_send_token_);
  offered_send_token_ = 0;
  ResetOutgoing();
  image_receipt_ = std::move(copy.receipt);
  auto& paths = copy.paths;
  if (copy.image) {
    image_cache_ = std::make_shared<Files>();
    image_cache_->directory = MakeCache();
    if (image_cache_->directory.empty()) return;
    const auto path = image_cache_->directory / "Screenshot.png";
    if (!copy.image.Write(path)) return;
    paths = {PathToUtf8(path)};
  }
  if (paths.empty() || paths.size() > kMaxFiles) return;
  Json list = Json::array();
  std::vector<Item> items;
  bool tree = false;
  const auto superseded = [this] {
    std::lock_guard lock(mutex_);
    return stopping_ || copy_.has_value() || generation_.load() != worker_generation_.load();
  };
  // Enumerate on the transfer worker. Only leaf names and parent IDs cross
  // the wire. The remote peer cannot choose another source at paste time.
  auto add = [&](auto&& self, const fs::path& path, uint32_t parent, size_t depth) -> bool {
    if (list.size() >= kMaxEntries || depth >= kMaxDepth || !path.is_absolute() ||
        superseded() || Linked(path)) return false;
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    const bool directory = fs::is_directory(status);
    if (ec || (directory ? !folders_ : !fs::is_regular_file(status))) return false;
    const auto size = directory ? 0 : fs::file_size(path, ec);
    const auto name = PathToUtf8(path.filename());
    if (ec || size > INT64_MAX || name.empty() || name.size() > 240) return false;
    const auto id = file_transfer::Session::NextFileId();
    Json record = {{"id", id}, {"name", name}, {"size", size}};
    if (copy.image) {
      if (!size || size > ClipboardImage::kMaxBytes) return false;
      record["mime"] = "image/png";
      if (image_receipt_) record["publish_ack"] = true;
    }
    if (parent) record["parent"] = parent;
    if (directory) record["directory"] = true;
    list.push_back(std::move(record));
    if (!directory) {
      items.push_back({id, PathToUtf8(path), name, size, depth});
      return true;
    }
    tree = true;
    for (fs::directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec))
      if (!self(self, it->path(), id, depth + 1)) return false;
    return !ec;
  };
  for (const auto& value : paths) {
    if (!add(add, PathFromUtf8(value), 0, 0)) {
      if (!superseded())
        LOG_WARN("Clipboard selection unsupported, inaccessible or too large (entries={})", list.size());
      return;
    }
  }
  auto offer = list.dump();
  if (superseded()) return;
  if (offer.size() > kMaxOffer) {
    LOG_WARN("Clipboard manifest too large: entries={} bytes={}", list.size(), offer.size());
    return;
  }
  send_token_ = copy.token;
  offered_send_token_ = send_token_;
  items_ = std::move(items);
  for (const auto& item : items_)
    if (progress_) progress_(item.id, item.name, item.size, 0, file_transfer::Status::Idle);
  send_activity_ = Clock::now();
  offer_type_ = tree ? kTreeOffer : kOffer;
  pending_offer_ = std::move(offer);
}

void ClipboardFileTransfer::PumpImage(uint32_t published) {
  // The keyboard queue can request a paste while the encoder is still running.
  // Send the hint in order after the manifest, never on an ordinary copy.
  if (image_receipt_ && pending_offer_.empty() && !ready_ &&
      image_receipt_->paste_requested.exchange(false)) {
    if (SendPacket(kPrefetch, send_token_) == file_transfer::kRetryLater)
      image_receipt_->paste_requested = true;
  }
  if (!acknowledge_image_ || (!published && !pending_published_ && !prefetch_)) return;
  if (!offered_ || !Current(offered_token_) || !offered_->valid()) return;
  if (published == offered_token_) image_published_ = pending_published_ = true;
  if (!image_published_) return;
  if (prefetch_) {
    prefetch_ = false;
    offered_->Request();
  }
  if (pending_published_)
    pending_published_ = SendPacket(kPublished, offered_token_) == file_transfer::kRetryLater;
}

void ClipboardFileTransfer::PumpFilePaste() {
  using State = ClipboardWriteReceipt::State;
  std::shared_ptr<FilePaste> request, response;
  {
    std::lock_guard lock(mutex_);
    if (!copy_) request = requested_paste_;
    response = incoming_paste_;
  }
  const auto send = [this](uint8_t type, const FilePaste& paste) {
    char payload[4];
    for (int i = 0; i < 4; ++i) payload[i] = static_cast<char>(paste.id >> (i * 8));
    return SendPacket(type, paste.token, payload, sizeof(payload));
  };
  if (request && request->state == State::Pending) {
    // StartCopy may still be enumerating when the shortcut is pressed.
    // Use the transfer's idle timeout, not a size-dependent total time limit.
    if (request->token != offered_send_token_) request->state = State::Rejected;
    else if (Clock::now() - std::max(request->started, send_activity_) > kTimeout)
      request->state = State::TimedOut;
    else if (request->id != sent_paste_ && pending_offer_.empty()) {
      const int result = send(kPreparePaste, *request);
      if (!result) sent_paste_ = request->id;
      else if (result != file_transfer::kRetryLater) request->state = State::Rejected;
    }
  }
  if (!response) return;
  const auto state = Current(response->token) && offered_ && offered_->valid()
      ? response->state.load() : State::Rejected;
  if (state == State::Pending) return;
  if (send(state == State::Applied ? kPasteReady : kPasteRejected, *response) ==
      file_transfer::kRetryLater) return;
  std::lock_guard lock(mutex_);
  if (incoming_paste_ == response) incoming_paste_.reset();
}

void ClipboardFileTransfer::SendOffer() {
  const int result = SendPacket(offer_type_, send_token_, pending_offer_.data(), pending_offer_.size());
  if (result == file_transfer::kRetryLater) return;
  if (result == 0) pending_offer_.clear();
  else {
    offered_send_token_ = 0;
    ResetOutgoing(file_transfer::Status::Failed);
  }
}

void ClipboardFileTransfer::StartNext() {
  if (next_ == items_.size()) {
    outgoing_.reset(); send_activity_ = Clock::now();
    if (applied_) FinishApplied();
    return;
  }
  const auto& item = items_[next_++];
  // A folder may have been replaced by a symbolic link since the copy.
  auto path = PathFromUtf8(item.path);
  for (size_t i = 0; i <= item.depth; ++i) {
    if (Linked(path)) {
      SendPacket(kFailed, send_token_); ResetOutgoing(file_transfer::Status::Failed); return;
    }
    path = path.parent_path();
  }
  outgoing_ = std::make_unique<file_transfer::Session>(
      [this](const char*, const char* data, size_t size) {
        return SendPacket(kChunk, send_token_, data, size);
      }, file_transfer::Session::Progress{}, file_transfer::Options{false, false, 0, true});
  if (!outgoing_->Start(PathFromUtf8(item.path), item.name, Clock::now(), item.id) ||
      outgoing_->Snapshot().total != item.size) {
    SendPacket(kFailed, send_token_); ResetOutgoing(file_transfer::Status::Failed);
  }
}

void ClipboardFileTransfer::ReportOutgoing() {
  if (!outgoing_ || !next_) return;
  auto& item = items_[next_ - 1];
  const auto state = outgoing_->Snapshot();
  // Native paste consumers wait for the complete batch.
  item.status = state.status == file_transfer::Status::Completed
      ? file_transfer::Status::Sending : state.status;
  if (progress_) progress_(item.id, item.name, state.total, state.acknowledged, item.status);
}

void ClipboardFileTransfer::FinishApplied() {
  if (image_receipt_) {
    image_receipt_->state = ImageReceipt::State::Applied;
    image_receipt_.reset();
  }
  for (auto& item : items_) {
    item.status = file_transfer::Status::Completed;
    if (progress_) progress_(item.id, item.name, item.size, item.size, item.status);
  }
  ResetOutgoing();
}

void ClipboardFileTransfer::StartReceive(uint32_t token) {
  if (!Current(token) || token != receive_token_ || incoming_ || !offered_ || !offered_->valid()) return;
  uint64_t total = 0;
  for (const auto& entry : offered_->entries()) total += entry.size;
  receiving_ = ReceiveProgress{.token = token, .files = expected_.size(), .total = total,
                               .image = offered_->IsImage()};
  if (receive_progress_) receive_progress_(*receiving_);
  files_ = std::make_shared<Files>();
  files_->directory = MakeCache();
  if (files_->directory.empty()) {
    FinishReceive(file_transfer::ReceiveStatus::Failed);
    SendPacket(kReject, token); ResetIncoming(); return;
  }
  incoming_ = std::make_unique<file_transfer::Session>(
      [this](const char*, const char* bytes, size_t length) {
        return SendPacket(kAck, receive_token_, bytes, length);
      }, [this](const auto& name, double fraction, bool sending, const std::string& path) {
        if (!sending && fraction == 1 && !path.empty()) received_[completed_id_] = path;
      }, file_transfer::Options{false, true, 1, true},
      [this](const file_transfer::ReceiveState& state) {
        completed_id_ = state.id;
        if (!receiving_) return;
        if (state.status == file_transfer::ReceiveStatus::Failed)
          LOG_WARN("Clipboard receive failed: id={} reason={} received={} total={}",
                   state.id, state.failure, state.received, state.total);
        received_bytes_[state.id] = state.received;
        receiving_->received = 0;
        for (const auto& [_, bytes] : received_bytes_) receiving_->received += bytes;
        receiving_->name = state.name;
        receiving_->completed_files = received_.size() +
            (state.status == file_transfer::ReceiveStatus::Completed ? 1 : 0);
        if (state.status == file_transfer::ReceiveStatus::Failed ||
            state.status == file_transfer::ReceiveStatus::Cancelled) FinishReceive(state.status);
        else if (receive_progress_) receive_progress_(*receiving_);
      });
  incoming_->SetDirectory(files_->directory);
  receive_activity_ = Clock::now();
  pending_ready_ = true;
}

void ClipboardFileTransfer::Handle(const std::string& packet) {
  const auto type = static_cast<uint8_t>(packet[0]);
  uint32_t token = 0;
  for (int i = 0; i < 4; ++i) token |= uint32_t(uint8_t(packet[i + 1])) << (i * 8);
  if (!token) return;
  const auto* data = packet.data() + kHeader;
  const auto size = packet.size() - kHeader;
  if (type == kPreparePaste || type == kPasteReady || type == kPasteRejected) {
    if (size != 4) return;
    uint32_t id = 0;
    for (int i = 0; i < 4; ++i) id |= uint32_t(uint8_t(data[i])) << (8 * i);
    if (!id) return;
    using State = ClipboardWriteReceipt::State;
    std::lock_guard lock(mutex_);
    if (type == kPreparePaste) {
      if (!offered_ || !Current(token) || offered_->IsImage()) return;
      incoming_paste_ = std::make_shared<FilePaste>(token, id, 0);
    } else if (requested_paste_ && requested_paste_->token == token &&
               requested_paste_->id == id && sent_paste_ == id &&
               requested_paste_->state == State::Pending) {
      requested_paste_->state = type == kPasteReady ? State::Applied : State::Rejected;
    }
  } else if (type == kOffer || type == kTreeOffer) {
    if (latest_receive_token_ && static_cast<int32_t>(token - latest_receive_token_) <= 0) return;
    latest_receive_token_ = token;
    FinishReceive(file_transfer::ReceiveStatus::Cancelled);
    current_receive_token_ = token;
    ResetIncoming();
    const auto reject = [&] { current_receive_token_ = 0; SendPacket(kReject, token); };
    const auto list = size <= kMaxOffer ? Json::parse(data, data + size, nullptr, false) : Json{};
    const bool tree = type == kTreeOffer;
    if ((tree && !folders_) || !list.is_array() || list.empty() ||
        list.size() > (tree ? kMaxEntries : kMaxFiles)) {
      reject(); return;
    }
    const auto& first = list.front();
    const bool image = !tree && list.size() == 1 && first.contains("mime") &&
                       first["mime"] == "image/png";
    const auto revision = begin_(image);
    if (!revision) { reject(); return; }
    acknowledge_image_ = image && first.contains("publish_ack") && first["publish_ack"] == true;
    image_published_ = pending_published_ = prefetch_ = false;
    std::map<uint32_t, uint64_t> expected;
    std::vector<ClipboardFilePromise::Entry> entries;
    std::map<uint32_t, size_t> directories;
    std::set<std::pair<uint32_t, std::string>> names;
    size_t roots = 0;
    uint64_t total = 0;
    for (const auto& entry : list) {
      if (!entry.is_object() || !entry.contains("id") || !entry["id"].is_number_unsigned() ||
          !entry.contains("size") || !entry["size"].is_number_unsigned() ||
          !entry.contains("name") || !entry["name"].is_string()) { reject(); return; }
      const auto raw_id = entry["id"].get<uint64_t>(), bytes = entry["size"].get<uint64_t>();
      if (!raw_id || raw_id > UINT32_MAX || bytes > INT64_MAX || bytes > UINT64_MAX - total) {
        reject(); return;
      }
      const auto id = static_cast<uint32_t>(raw_id);
      if (expected.count(id) || directories.count(id)) { reject(); return; }
      const auto name = entry["name"].get<std::string>();
      if (name.empty() || name.size() > 240 || name == "." || name == ".." ||
          name.find_first_of("/\\") != std::string::npos || name.find('\0') != std::string::npos) {
        reject(); return;
      }
      uint32_t parent = 0;
      bool directory = false;
      if (tree) {
        if ((entry.contains("parent") && (!entry["parent"].is_number_unsigned() ||
              entry["parent"].get<uint64_t>() > UINT32_MAX)) ||
            (entry.contains("directory") && !entry["directory"].is_boolean())) { reject(); return; }
        parent = entry.value("parent", 0u);
        directory = entry.value("directory", false);
        if ((parent && !directories.count(parent)) || (!parent && ++roots > kMaxFiles) ||
            !file_transfer::Session::IsSafeName(name) || !names.emplace(parent, name).second ||
            (directory && bytes)) { reject(); return; }
        const size_t depth = parent ? directories.at(parent) + 1 : 0;
        if (depth >= kMaxDepth) { reject(); return; }
        if (directory) directories.emplace(id, depth);
      }
      if (image && (!bytes || bytes > ClipboardImage::kMaxBytes || name != "Screenshot.png")) {
        reject(); return;
      }
      if (!directory) expected.emplace(id, bytes);
      entries.push_back({id, name, bytes, directory, parent});
      total += bytes;
    }
    receive_token_ = token;
    expected_ = std::move(expected);
    offered_token_ = token;
    offered_ = std::make_shared<ClipboardFilePromise>(std::move(entries), image);
    offer_(offered_, *revision, token);
  } else if (type == kPublished && !size && image_receipt_ && token == send_token_) {
    image_receipt_->state = ImageReceipt::State::Applied;
  } else if (type == kPrefetch && !size && acknowledge_image_ && token == offered_token_) {
    prefetch_ = pending_published_ = true;
  } else if (type == kReady && !size && token == send_token_ && !ready_ && pending_offer_.empty()) {
    ready_ = true; send_activity_ = Clock::now(); StartNext();
  } else if (type == kChunk && incoming_ && !pending_ready_ && token == receive_token_) {
    FileChunkView chunk;
    if (!DecodeFileChunk(data, size, &chunk)) return;
    const auto found = expected_.find(chunk.header.file_id);
    if (found == expected_.end() || found->second != chunk.header.total_size ||
        received_.count(chunk.header.file_id)) return;
    const auto& entries = offered_->entries();
    const auto entry = std::find_if(entries.begin(), entries.end(),
        [&](const auto& value) { return value.id == chunk.header.file_id; });
    if (chunk.header.flags & 0x01) {
      if (entry == entries.end() || chunk.file_name != entry->name) {
        FinishReceive(file_transfer::ReceiveStatus::Failed);
        SendPacket(kReject, token); ResetIncoming(); return;
      }
    }
    receive_activity_ = Clock::now();
    if (!incoming_->Receive(data, size)) {
      FinishReceive(file_transfer::ReceiveStatus::Failed);
      SendPacket(kReject, token); ResetIncoming(); return;
    }
  } else if (type == kAck && outgoing_ && token == send_token_) {
    outgoing_->Ack(data, size); send_activity_ = Clock::now();
  } else if ((type == kCancel || type == kFailed) && !size) {
    if (!latest_receive_token_ || static_cast<int32_t>(token - latest_receive_token_) > 0)
      latest_receive_token_ = token;
    if (token == receive_token_) ResetIncoming();
    if (receiving_ && receiving_->token == token)
      FinishReceive(type == kFailed ? file_transfer::ReceiveStatus::Failed
                                    : file_transfer::ReceiveStatus::Cancelled);
    if (current_receive_token_ == token) {
      current_receive_token_ = 0;
      if (offered_) offered_->Cancel();
    }
  } else if (type == kReject && !size) {
    if (token == send_token_) ResetOutgoing(file_transfer::Status::Failed);
    if (token == offered_send_token_) offered_send_token_ = 0;
    std::lock_guard lock(mutex_);
    if (requested_paste_ && requested_paste_->token == token)
      requested_paste_->state = ClipboardWriteReceipt::State::Rejected;
  } else if (type == kApplied && !size && token == send_token_) {
    applied_ = true;
    if (!outgoing_ && ready_ && next_ == items_.size()) FinishApplied();
  }
}

void ClipboardFileTransfer::CompleteReceive() {
  if (!receiving_ || received_.size() != expected_.size() || incoming_->HasPendingAck()) return;
  if (!Current(receive_token_) || !offered_->valid()) {
    FinishReceive(file_transfer::ReceiveStatus::Cancelled);
    SendPacket(kReject, receive_token_); ResetIncoming(); return;
  }
  if (files_->paths.empty()) {
    // The receive engine has closed the files. Check the cache before acknowledging the batch.
    files_->paths.reserve(offered_->entries().size());
    uint64_t cache_bytes = 0;
    for (const auto& entry : offered_->entries()) {
      if (entry.directory) {
        files_->paths.emplace_back();
        continue;
      }
      const auto& path = received_.at(entry.id);
      std::error_code error;
      const auto size = fs::file_size(PathFromUtf8(path), error);
      if (error || size != entry.size) {
        LOG_WARN("Clipboard cache size check failed: token={} id={} expected={} actual={} error={}",
                 receive_token_, entry.id, entry.size,
                 error ? "unavailable" : std::to_string(size), error.value());
        FinishReceive(file_transfer::ReceiveStatus::Failed);
        SendPacket(kReject, receive_token_); ResetIncoming(); return;
      }
      cache_bytes += size;
      files_->paths.push_back(path);
    }
    LOG_INFO("Clipboard cache verified: token={} files={} expected={} actual={}",
             receive_token_, expected_.size(), receiving_->total, cache_bytes);
  }
  if (offered_->IsImage() && files_->png.empty()) {
    const auto& entry = offered_->entries().front();
    std::ifstream input(PathFromUtf8(received_.at(entry.id)), std::ios::binary);
    files_->png.resize(static_cast<size_t>(entry.size));
    if (!input.read(reinterpret_cast<char*>(files_->png.data()), files_->png.size()) ||
        ClipboardImage::PngSize(files_->png.data(), files_->png.size()) != files_->png.size()) {
      FinishReceive(file_transfer::ReceiveStatus::Failed);
      SendPacket(kReject, receive_token_); ResetIncoming(); return;
    }
  }
  const int result = SendPacket(kApplied, receive_token_);
  if (result == file_transfer::kRetryLater) return;
  if (result != 0) LOG_WARN("Clipboard completion not accepted: result={}", result);
  offered_->Resolve(files_);
  FinishReceive(file_transfer::ReceiveStatus::Completed);
  ResetIncoming();
}

void ClipboardFileTransfer::Run() {
  try {
    for (;;) {
      std::deque<std::string> packets;
      std::optional<LocalCopy> copy;
      uint32_t published = 0;
      uint32_t paste = 0;
      std::deque<uint32_t> cancellations;
      uint64_t generation;
      {
        std::unique_lock lock(mutex_);
        wake_.wait_for(lock, std::chrono::milliseconds(5), [this] {
          return stopping_ || generation_.load() != worker_generation_.load() ||
                 copy_.has_value() || !packets_.empty() || !cancellations_.empty() || paste_ || published_;
        });
        if (stopping_) break;
        generation = generation_.load();
        packets.swap(packets_); queued_bytes_ = 0; copy.swap(copy_);
        cancellations.swap(cancellations_);
        paste = std::exchange(paste_, 0);
        published = std::exchange(published_, 0);
      }
      if (generation != worker_generation_.load()) {
        StartCopy({});
        if (offered_token_) SendPacket(kReject, offered_token_);
        FinishReceive(file_transfer::ReceiveStatus::Cancelled);
        ResetIncoming();
        offered_.reset();
        offered_token_ = 0;
        current_receive_token_ = 0;
        worker_generation_.store(generation);
      }
      if (copy) {
        try {
          StartCopy(std::move(*copy));
          if (image_cache_ && !send_token_) ResetOutgoing(file_transfer::Status::Failed);
        } catch (const std::exception&) {
          LOG_WARN("Could not enumerate clipboard selection");
          ResetOutgoing(file_transfer::Status::Failed);
        }
      }
      for (auto token : cancellations) {
        SendPacket(kReject, token);
        if (token == offered_token_) {
          FinishReceive(file_transfer::ReceiveStatus::Cancelled);
          ResetIncoming();
        }
      }
      for (const auto& packet : packets) Handle(packet);
      if (!pending_offer_.empty()) SendOffer();
      PumpImage(published);
      PumpFilePaste();
      if (paste) StartReceive(paste);
      if (pending_ready_) {
        const int result = SendPacket(kReady, receive_token_);
        pending_ready_ = result == file_transfer::kRetryLater;
        if (!pending_ready_ && result != 0) {
          FinishReceive(file_transfer::ReceiveStatus::Failed);
          ResetIncoming();
        }
      }
      if (incoming_ && !pending_ready_) {
        incoming_->Pump();
        if (!receiving_) ResetIncoming();
        else CompleteReceive();
      }
      if (outgoing_) {
        outgoing_->Pump();
        const auto state = outgoing_->Snapshot();
        ReportOutgoing();
        if (state.status == file_transfer::Status::Completed) StartNext();
        else if (state.status != file_transfer::Status::Sending) {
          LOG_WARN("Clipboard send failed: id={} reason={} acknowledged={} total={}",
                   state.id, state.failure, state.acknowledged, state.total);
          SendPacket(kFailed, send_token_); ResetOutgoing(file_transfer::Status::Failed);
        }
      }
      const auto now = Clock::now();
      if (send_token_ && (ready_ || !pending_offer_.empty()) && now - send_activity_ > kTimeout) {
        SendPacket(kFailed, send_token_); ResetOutgoing(file_transfer::Status::Failed);
      }
      if (receiving_ && now - receive_activity_ > kTimeout) {
        SendPacket(kReject, receiving_->token);
        FinishReceive(file_transfer::ReceiveStatus::Failed); ResetIncoming();
      }
    }
  } catch (const std::exception&) {
    // Filesystem/JSON failures must never terminate the desktop process.
  }
  FinishReceive(file_transfer::ReceiveStatus::Cancelled);
  ResetOutgoing(); ResetIncoming();
  current_receive_token_ = 0;
  { std::lock_guard lock(mutex_); stopping_ = true; }
}

}  // namespace crossdesk
