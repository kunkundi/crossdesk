#include "features/file_transfer/file_transfer_manager.h"

#include "runtime/gui_runtime.h"

namespace crossdesk {
using file_transfer::HashFile;
using file_transfer::ResumeCache;
using file_transfer::ResumeMessage;
using file_transfer::ResumePoint;

void FileTransferManager::AdvertiseResume(HostInfo& info) const {
  if (!run_id_.empty()) std::copy_n(run_id_.c_str(), sizeof(info.file_resume_id), info.file_resume_id);
}

std::string FileTransferManager::ResumePeer(const std::string& remote, PeerEventHandler* expected) {
  std::lock_guard lock(browser_mutex_);
  const auto peer = browser_peers_.find(remote);
  const auto caps = browser_capabilities_.find(remote);
  if (peer == browser_peers_.end() || (expected && peer->second.get() != expected) ||
      caps == browser_capabilities_.end() || !caps->second.supported) return {};
  return caps->second.resume_peer;
}

// Hashing a large file must not block the shared disk writer or an RTC callback.
bool FileTransferManager::PostVerification(std::function<void()> task) {
  std::lock_guard lock(workers_mutex_);
  if (stopping_ || checking_ >= 4) return false;
  std::erase_if(workers_, [](auto& worker) {
    return worker.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
  });
  ++checking_;
  workers_.push_back(std::async(std::launch::async, [this, task = std::move(task)] {
    task();
    --checking_;
  }));
  return true;
}

void FileTransferManager::ConfigureVerification(const std::shared_ptr<FileReceiver>& receiver,
    const std::string& remote, const std::string& peer) {
  const auto save = [this, remote, peer](const ResumePoint& point, bool restart) {
    Entry item;
    item.peer = peer;
    item.point = point;
    item.point.cancelled.reset();
    item.restart = restart;
    if (restart) item.point.partial.clear();  // Session removes the rejected file.
    {
      std::lock_guard lock(received_state_.file_transfer_list_mutex_);
      const auto& rows = received_state_.file_transfer_list_;
      for (auto it = rows.rbegin(); it != rows.rend(); ++it)
        if (it->remote_id == remote && it->wire_file_id == point.id) {
          item.row = it->file_id;
          break;
        }
    }
    return !stopping_ && suspended_.Save(std::move(item));
  };
  auto& engine = receiver->Engine();
  engine.SetResumeCallbacks(
      [save](const ResumePoint& point) { return save(point, false); },
      [this, save](const ResumePoint& point) {
        const auto stopped = [&] { return stopping_ || point.cancelled->load(); };
        auto hash = HashFile(point.partial, 0, stopped);
        if (hash && hash->size == point.total && hash->full == point.digest) return true;
        if (!stopped()) save(point, true);
        return false;
      });
  engine.SetVerificationDispatcher([this, weak = std::weak_ptr<FileReceiver>(receiver)](auto task) {
    auto owner = weak.lock();
    if (!owner) return false;
    // At capacity, apply backpressure on the disk writer instead of dropping
    // a fully received file. Never run a digest on the network callback.
    if (!PostVerification([owner, task] { task(); })) task();
    return true;
  });
}

void FileTransferManager::AnnotateSuspended(const std::string& remote,
    std::vector<FileTransferState::FileTransferInfo>& files) {
  if (remote.empty()) return;
  const auto peer = ResumePeer(remote);
  if (peer.empty()) return;
  const auto now = ResumeCache::Clock::now();
  for (const auto& item : suspended_.List(peer, now)) {
    auto it = std::find_if(files.begin(), files.end(), [&](const auto& f) { return f.file_id == item.row; });
    if (it == files.end()) {
      // Direct connections get a new routing key on every dial. Only recover
      // the suspended row, never an old connection's directory permissions.
      auto& row = files.emplace_back();
      row.file_id = item.row;
      row.file_name = item.point.name;
      row.remote_id = remote;
      row.file_size = item.point.total;
      row.receiving = item.Receiving();
      row.sent_bytes = item.point.offset;
      row.status = FileTransferState::FileTransferStatus::Failed;
      it = std::prev(files.end());
    }
    if (it->status != FileTransferState::FileTransferStatus::Failed) continue;
    it->verifying = item.busy_until > now;
    it->can_restart = !it->verifying && item.restart;
    it->resumable = !it->verifying && !item.restart;
    it->resume_limit = item.limit;
  }
}

bool FileTransferManager::ResumeTransfer(const std::string& remote, uint32_t id, bool restart) {
  if (!BrowserConnected(remote)) return false;
  for (const auto& item : suspended_.List(ResumePeer(remote))) {
    if (item.row != id || item.restart != restart) continue;
    if (!item.Receiving()) return EnqueueResume(remote, item, restart);
    if (!suspended_.Claim(item)) return false;
    auto request = ResumeMessage(restart ? "request_restart" : "request", item.point.token, item.point.id);
    if (SendBrowser(remote, request)) return true;
    suspended_.Release(item);
  }
  return false;
}

void FileTransferManager::DiscardTransfer(const std::string& remote, uint32_t id) {
  for (const auto& item : suspended_.List(ResumePeer(remote))) {
    if (item.row != id) continue;
    suspended_.Discard(item.peer, item.point.token);
    SendBrowser(remote, ResumeMessage("discard", item.point.token, item.point.id));
    break;
  }
}

bool FileTransferManager::EnqueueResume(const std::string& remote, const Entry& item, bool restart) {
  if (item.Receiving() || (!restart && item.restart) || !BrowserConnected(remote) ||
      ResumePeer(remote) != item.peer || !suspended_.Claim(item)) return false;
  auto props = owner_.FindRemoteSession(remote);
  auto& state = state_for(props);
  using Status = FileTransferState::FileTransferStatus;
  FileTransferState::FileTransferInfo info;
  {
    std::lock_guard lock(received_state_.file_transfer_list_mutex_);
    if (auto it = archived_uploads_.find(item.row); it != archived_uploads_.end()) {
      info = it->second;
      if (info.remote_id != remote) info.parent_id = 0;
      archived_uploads_.erase(it);
    }
  }
  {
    std::lock_guard lock(state.file_transfer_list_mutex_);
    auto& list = state.file_transfer_list_;
    auto it = std::find_if(list.begin(), list.end(), [&](const auto& row) { return row.file_id == item.row; });
    auto& row = it == list.end() ? list.emplace_back(std::move(info)) : *it;
    if (row.remote_id != remote) row.parent_id = 0;
    row.remote_id = remote;
    row.file_id = item.row;
    row.file_path = item.source;
    row.file_size = item.point.total;
    row.file_name = item.point.name;
    row.status = Status::Queued;
    row.verifying = false;
    row.rates = {};
  }
  {
    std::lock_guard lock(state.file_queue_mutex_);
    state.file_send_queue_.push({item.source, owner_.file_label_, remote, item.row, {}, true,
                                item.point.token, restart, browser_.Generation(remote)});
  }
  ProcessQueue(props);
  return true;
}

// The sender's existing serial worker drives negotiation. Never trust a saved
// ACK: a dropped ACK may trail the receiver's closed, contiguous prefix.
bool FileTransferManager::PrepareVerifiedSend(const QueuedFile& file, PeerEventHandler* events,
    const std::function<bool()>& stopped, Entry& item) {
  const auto& peer = item.peer;
  auto& point = item.point;
  auto request = [&](Json message) -> Json {
    {
      std::lock_guard lock(replies_mutex_);
      replies_[point.id] = {peer, point.token, message.at("action").get<std::string>(), {}};
    }
    const bool sent = SendBrowser(file.remote_id, message, events);
    const auto deadline = ResumeCache::Clock::now() + (message.at("action") == "continue"
        ? std::chrono::seconds(900) : std::chrono::seconds(30));
    std::unique_lock lock(replies_mutex_);
    auto& reply = replies_.at(point.id).reply;
    while (sent && reply.is_null() && ResumeCache::Clock::now() < deadline) {
      lock.unlock();
      const bool done = stopped();
      lock.lock();
      if (done) break;
      reply_ready_.wait_for(lock, std::chrono::milliseconds(100), [&] { return !reply.is_null(); });
    }
    auto result = std::move(reply);
    replies_.erase(point.id);
    return result;
  };
  const bool retry = !file.resume_token.empty();
  if (retry && !file.restart) {
    const auto reply = request(ResumeMessage("query", point.token, point.id));
    if (reply.is_null()) return false;
    const auto status = reply.at("status");
    if (status != "ok") {
      if (status == "missing") suspended_.Discard(peer, point.token);
      if (status == "changed" || status == "limit") suspended_.RestartOnly(item, status == "limit");
      return false;
    }
    point.offset = reply.at("offset").get<uint64_t>();
    if (!point.offset || point.offset >= point.total) return false;
  } else point.offset = 0;
  auto hash = HashFile(file.file_path, point.offset, stopped);
  if (stopped()) return false;
  if (!hash || (retry && !file.restart && (hash->full != point.digest || hash->size != point.total))) {
    if (retry) {
      suspended_.RestartOnly(item);
      SendBrowser(file.remote_id, ResumeMessage("changed", point.token, point.id), events);
    }
    return false;
  }
  point.digest = hash->full;
  point.total = hash->size;
  auto message = ResumeMessage(!retry ? "begin" : file.restart ? "restart" : "continue", point.token, point.id);
  message["total"] = point.total;
  message["digest"] = point.digest;
  if (point.offset) {
    message["prefix"] = hash->prefix;
    message["offset"] = point.offset;
  }
  const auto reply = request(std::move(message));
  if (reply.is_null()) return false;
  if (reply.at("status") != "ok" || reply.at("offset") != point.offset) {
    if (retry && reply.at("status") == "changed") suspended_.RestartOnly(item);
    if (retry && reply.at("status") == "missing") suspended_.Discard(peer, point.token);
    return false;
  }
  if (retry && !suspended_.Take(item)) return false;
  item.restart = item.limit = false;
  return true;
}

void FileTransferManager::HandleResume(const std::string& remote,
    const std::shared_ptr<PeerEventHandler>& events, const Json& message, bool opened) {
  if (!file_transfer::ValidResumeMessage(message)) return;
  const auto peer = ResumePeer(remote, events.get());
  if (peer.empty()) return;
  const auto token = message.at("token").get<std::string>();
  const auto wire = message.at("file_id").get<uint32_t>();
  const auto& action = message.at("action");
  if (action == "reply") {
    std::lock_guard lock(replies_mutex_);
    auto it = replies_.find(wire);
    if (it != replies_.end() && it->second.peer == peer && it->second.token == token &&
        message.value("phase", Json{}) == it->second.phase && it->second.reply.is_null()) {
      it->second.reply = message;
      reply_ready_.notify_all();
    }
    return;
  }
  if (action == "discard") {
    suspended_.Discard(peer, token);
    return;
  }
  auto cached = suspended_.Find(peer, token);
  auto reply = ResumeMessage("reply", token, wire);
  reply["phase"] = action;
  reply["offset"] = uint64_t{0};
  reply["status"] = "missing";
  if (action == "begin") {
    // Initial verification can only upgrade a destination the browser already
    // reserved for this exact wire ID, including a single-use drag target.
    auto receiver = ReceiverFor(events.get(), remote);
    if (!cached && receiver && receiver->Engine().ExpectVerified(wire,
          {token, message.at("digest").get<std::string>(), message.at("total").get<uint64_t>()}))
      reply["status"] = "ok";
  } else if (action == "request" || action == "request_restart") {
    // Never let an incoming host reopen a controller's local source without
    // the controller opening its browser in this connection.
    if (cached && (opened || !owner_.FindRemoteSession(remote)) &&
        EnqueueResume(remote, *cached, action == "request_restart")) return;
    SendBrowser(remote, ResumeMessage(cached ? "busy" : "discard", token, wire), events.get());
    return;
  } else if (action == "changed" || action == "busy") {
    if (cached) {
      if (action == "changed") suspended_.RestartOnly(*cached);
      else suspended_.Release(*cached);
    }
    return;
  } else if (cached && cached->Receiving() && (opened || !owner_.FindRemoteSession(remote))) {
    if (action == "query") {
      reply["offset"] = cached->point.offset;
      reply["status"] = cached->limit ? "limit" : cached->restart ? "changed" : "ok";
    } else if (action == "continue" || action == "restart") {
      if (PostVerification([this, remote, events, message, item = *cached] {
            AcceptResume(remote, events, message, item);
          })) return;
      reply["status"] = "busy";
      suspended_.Release(*cached);
    }
  }
  SendBrowser(remote, reply, events.get());
}

void FileTransferManager::AcceptResume(const std::string& remote,
    const std::shared_ptr<PeerEventHandler>& events, const Json& message, Entry item) {
  const auto wire = message.at("file_id").get<uint32_t>();
  const auto& point = item.point;
  const bool restart = message.at("action") == "restart";
  const auto total = message.at("total").get<uint64_t>();
  const auto digest = message.at("digest").get<std::string>();
  auto reply = ResumeMessage("reply", point.token, wire);
  reply["phase"] = message.at("action");
  reply["status"] = "changed";
  reply["offset"] = uint64_t{0};
  auto stopped = [&] {
    return stopping_ || !events->IsActive() || ResumePeer(remote, events.get()) != item.peer ||
           !suspended_.Find(item.peer, point.token);
  };
  std::error_code ec;
  // FileBrowser originally reserved a canonical destination. A replaced
  // directory must not redirect either the prefix or a fresh copy.
  const bool same_directory = std::filesystem::canonical(point.directory, ec) == point.directory && !ec;
  const bool valid = same_directory && (restart || (!item.restart && total == point.total && digest == point.digest &&
      message.at("offset") == point.offset &&
      file_transfer::MatchPrefix(point, message.at("prefix").get<std::string>(), stopped)));
  if (stopped() || !BrowserConnected(remote)) {
    suspended_.Release(item);
    return;
  }
  auto receiver = ReceiverFor(events.get(), remote);
  if (!valid) suspended_.RestartOnly(item);
  else if (receiver && suspended_.Take(item)) {
    auto& engine = receiver->Engine();
    // Serialize admission and row binding with disconnect. No hashing under
    // the manager lock and no control send until the mapping is visible.
    std::lock_guard sessions(sessions_mutex_);
    const bool accepted = restart
        ? engine.ReserveVerified(wire, point.directory, point.name, {point.token, digest, total})
        : engine.ResumeReceive(wire, point);
    if (accepted) {
      if (restart) ResumeCache::Remove(point);
      std::lock_guard lock(received_state_.file_transfer_list_mutex_);
      auto& list = received_state_.file_transfer_list_;
      for (size_t i = 0; i < list.size(); ++i) {
        auto& row = list[i];
        if (row.file_id != item.row) continue;
        if (row.remote_id != remote) row.parent_id = 0;
        row.remote_id = remote;
        row.wire_file_id = wire;
        row.sent_bytes = restart ? 0 : point.offset;
        row.file_size = total;
        row.status = FileTransferState::FileTransferStatus::Receiving;
        reserved_rows_[{remote, wire}] = i;
        reply["offset"] = row.sent_bytes;
        reply["status"] = "ok";
        break;
      }
    } else {
      // A receiver at its concurrency limit can accept this same prefix later.
      reply["status"] = "busy";
      if (!suspended_.Save(item, item.expires - ResumeCache::kLifetime))
        ResumeCache::Remove(point);
    }
  } else reply["status"] = "missing";
  if (!SendBrowser(remote, reply, events.get()) && receiver && reply["status"] == "ok") {
    if (restart) receiver->CancelReceive(wire);
    else receiver->Engine().InterruptReceive(wire);
  }
}

}  // namespace crossdesk
