#include "features/file_transfer/file_transfer_manager.h"

#include <algorithm>
#include <random>
#include <string_view>
#include <thread>

#include "filesystem_utf8.h"
#include "drop_directory.h"
#include "rd_log.h"
#include "runtime/gui_runtime.h"

namespace crossdesk {

FileTransferManager::FileTransferManager(GuiRuntime& owner)
    : owner_(owner), browser_(
        [this](const auto& remote, const auto& message) { return SendBrowser(remote, message); },
        [this](const auto& remote, const auto& path, uint32_t id, const std::string& transfer_id, bool requested_by_peer) {
          if (!BrowserConnected(remote)) return false;
          auto props = owner_.FindRemoteSession(remote);
          if (ProcessSelectedFile(path, props, owner_.file_label_, remote, id, transfer_id, requested_by_peer))
            return true;
          if (!requested_by_peer || transfer_id.empty()) {
            const auto cancel = EncodeFileCancel(id, 0);
            SendBrowserFrame(remote, cancel.data(), cancel.size(), owner_.file_label_);
          }
          return false;
        },
        [this](const auto& remote, uint32_t id, const auto& directory) {
          return ReserveFile(remote, id, directory, {});
        },
        [this](const auto& remote, uint32_t id) {
          if (!BrowserConnected(remote)) return false;
          for (const auto& info : BrowserTransfers(remote))
            if (!info.receiving && (info.wire_file_id ? info.wire_file_id : info.file_id) == id)
              return CancelSend(info.file_id);
          return false;
        },
#ifdef __OHOS__
        {},
#else
        DropDirectoryAtPoint,
#endif
        [this](const auto& remote, const auto& message) { ObserveTransfer(remote, message); },
#ifdef __OHOS__
        {},
#else
        DragFilesAtPoint,
#endif
        [this](const auto& remote, uint32_t id, const auto& directory, const auto& name) {
          return ReserveFile(remote, id, directory, name);
        }),
      writer_([this] { WriteIncoming(); }) {}
FileTransferManager::~FileTransferManager() { Shutdown(); }

uint32_t FileTransferManager::ListBrowserDirectory(const std::string& remote,
                                                 const std::string& path, bool local) {
#ifdef __OHOS__
  // Harmony has no browsable process home. Use the same granted folder or
  // sandbox inbox as incoming files, never as a directory requested from a peer.
  if (local && path.empty()) {
    auto folder = owner_.config_center_->GetFileTransferSavePath();
    if (folder.empty()) folder = PathToUtf8(FileReceiver::GetDefaultDesktopPath());
    return browser_.List(remote, folder, true);
  }
#endif
  return browser_.List(remote, path, local);
}

bool FileTransferManager::ReserveFile(const std::string& remote, uint32_t id,
                                      const std::filesystem::path& directory, const std::string& name) {
  if (!BrowserConnected(remote)) return false;
  std::shared_ptr<PeerEventHandler> events;
  { std::lock_guard lock(browser_mutex_); events = browser_peers_[remote]; }
  const auto receiver = ReceiverFor(events.get(), remote);
  return receiver && receiver->ReserveDirectory(id, directory, name);
}

void FileTransferManager::Shutdown() {
  browser_.Stop();
  std::vector<std::future<void>> workers;
  {
    std::lock_guard lock(workers_mutex_);
    stopping_ = true;
    workers.swap(workers_);
  }
  {
    std::lock_guard lock(incoming_mutex_);
    incoming_.clear();
    incoming_bytes_ = 0;
  }
  incoming_ready_.notify_one();
  if (writer_.joinable()) writer_.join();
  {
    std::lock_guard lock(sessions_mutex_);
    for (auto& [id, sender] : senders_) sender.session->Cancel();
    for (auto& [handler, peers] : receivers_)
      for (auto& [id, receiver] : peers) receiver.session->Cancel();
    receivers_.clear();
  }
  wake_.notify_all();
  for (auto& worker : workers) worker.wait();
  suspended_.Clear();
}

FileTransferManager::FileTransferState& FileTransferManager::global_state() { return global_state_; }
FileTransferManager::FileTransferState& FileTransferManager::received_state() { return received_state_; }
FileTransferManager::FileTransferState& FileTransferManager::state_for(const std::shared_ptr<RemoteSession>& props) {
  return props ? props->file_transfer_ : global_state_;
}

bool FileTransferManager::ProcessSelectedFile(const std::string& path,
    const std::shared_ptr<RemoteSession>& props, const std::string& file_label,
    const std::string& remote_id, uint32_t file_id, const std::string& transfer_id,
    bool requested_by_peer) {
  if (path.empty() || stopping_ || (props && (props->closing_ || props->view_only_))) return false;
  const auto file_path = PathFromUtf8(path);
  std::error_code ec;
  if (!std::filesystem::is_regular_file(file_path, ec)) return false;
  const auto size = std::filesystem::file_size(file_path, ec);
  if (ec) return false;
  auto& state = state_for(props);
  // Allocate once at enqueue time so queued and active notifications keep the
  // same identity, including repeated sends of the same path.
  const auto id = file_id ? file_id : file_transfer::Session::NextFileId();
  uint32_t parent_id = 0;
  if (!requested_by_peer && !transfer_id.empty()) {
    std::lock_guard lock(received_state_.file_transfer_list_mutex_);
    const auto batch = batches_.find(transfer_id);
    if (batch != batches_.end() && !batch->second.receiving && batch->second.remote_id == remote_id)
      parent_id = batch->second.file_id;
  }
  {
    std::lock_guard lock(state.file_transfer_list_mutex_);
    FileTransferState::FileTransferInfo info;
    info.parent_id = parent_id;
    info.notify_locally = !requested_by_peer;
    const auto name = file_path.filename().u8string();
    info.file_name.assign(name.begin(), name.end());
    info.remote_id = props ? props->remote_id_ : remote_id;
    info.file_path = file_path; info.file_size = size;
    info.file_id = id;
    info.status = FileTransferState::FileTransferStatus::Queued;
    state.file_transfer_list_.push_back(std::move(info));
  }
  state.file_transfer_window_visible_ = true;
  {
    std::lock_guard lock(state.file_queue_mutex_);
    state.file_send_queue_.push({file_path, file_label, props ? props->remote_id_ : remote_id, id,
                                requested_by_peer ? transfer_id : std::string{}, !transfer_id.empty(), {}, false,
                                browser_.Generation(remote_id)});
  }
  ProcessQueue(props);
  return true;
}

void FileTransferManager::ProcessQueue(std::shared_ptr<RemoteSession> props) {
  std::lock_guard workers_lock(workers_mutex_);
  auto& state = state_for(props);
  if (stopping_ || state.file_sending_) return;
  FileTransferState::QueuedFile file;
  {
    std::lock_guard lock(state.file_queue_mutex_);
    if (state.file_send_queue_.empty()) return;
    file = state.file_send_queue_.front(); state.file_send_queue_.pop();
    state.file_sending_ = true;
  }
  std::erase_if(workers_, [](auto& worker) {
    return worker.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
  });
  workers_.push_back(std::async(std::launch::async, [this, props, file] {
    auto& state = state_for(props);
    const auto id = file.file_id;
    const bool retry = !file.resume_token.empty();
    const auto wire = retry ? file_transfer::Session::NextFileId() : id;
    MiniRtcPeerPtr* peer;
    std::shared_ptr<PeerEventHandler> events;
    {
      std::shared_lock lock(owner_.remote_sessions_mutex_);
      events = props ? props->peer_events_ : owner_.ControllerEventsLocked(file.remote_id);
      peer = events ? events->BoundPeer(props ? props->peer_ : owner_.peer_) : nullptr;
    }
    auto session = std::make_shared<file_transfer::Session>(
        [this, peer, events, file, props](const char*, const char* data, size_t size) {
          if (!peer || !events || (props && (props->closing_ || props->view_only_)) ||
              (!props && !owner_.IsAuthorizedController(file.remote_id))) return -1;
          auto callback = events->EnterCallback();
          if (!callback || !events->DataAllowed()) return -1;
          const auto wire_id = events->WireId(file.remote_id);
          const int result = PeerSendReliableDataFrameToPeer(
              peer, data, size, file.file_label.c_str(), wire_id.data(), wire_id.size());
          return result == MiniRtcSendWouldBlock ? file_transfer::kRetryLater : result;
        }, file_transfer::Session::Progress{}, file_transfer::Options{false, false, 0, true});
    state.file_sent_bytes_ = 0; state.file_total_bytes_ = 0;
    state.current_file_id_ = id;
    TransferRateSampler rate{std::chrono::steady_clock::now()};
    bool cancelled = false;
    {
      std::lock_guard lock(state.file_transfer_list_mutex_);
      for (auto& info : state.file_transfer_list_) {
        if (info.file_id == id) {
          cancelled = info.status == FileTransferState::FileTransferStatus::Cancelled;
          if (!cancelled) info.status = FileTransferState::FileTransferStatus::Sending;
          info.file_id = id; info.sent_bytes = 0;
          break;
        }
      }
    }
    const auto name = file.file_path.filename().u8string();
    const auto peer_key = file.browser_file ? ResumePeer(file.remote_id, events.get()) : std::string{};
    const bool verified = retry || !peer_key.empty();
    Entry item;
    const auto current = [&] {
      return !file.browser_file || browser_.Generation(file.remote_id) == file.generation;
    };
    bool prepared = !verified && current();
    if (verified && !cancelled && events && !peer_key.empty()) {
      if (retry) {
        if (auto cached = suspended_.Find(peer_key, file.resume_token)) item = *cached;
      } else {
        item.peer = peer_key;
        item.row = id;
        item.source = file.file_path;
        item.point.token = file_transfer::RandomToken();
        item.point.name.assign(name.begin(), name.end());
      }
      item.point.id = wire;
      const auto stopped = [&] {
        if (!current() || stopping_ || !events->IsActive() || (props && (props->closing_ || props->view_only_)) ||
            ResumePeer(file.remote_id, events.get()) != peer_key) return true;
        std::lock_guard lock(state.file_transfer_list_mutex_);
        for (const auto& info : state.file_transfer_list_) if (info.file_id == id) {
          cancelled = info.status == FileTransferState::FileTransferStatus::Cancelling;
          break;
        }
        return cancelled;
      };
      {
        std::lock_guard lock(state.file_transfer_list_mutex_);
        for (auto& info : state.file_transfer_list_) if (info.file_id == id) {
          info.verifying = true;
          info.wire_file_id = wire;
        }
      }
      prepared = item.row == id && item.source == file.file_path && !item.point.token.empty() &&
          !stopped() && PrepareVerifiedSend(file, events.get(), stopped, item);
      if (retry && !prepared) {
        suspended_.Release(item);
        if (!cancelled) SendBrowser(file.remote_id, file_transfer::ResumeMessage("busy", file.resume_token, wire), events.get());
      }
    }
    bool started = false;
    {
      std::lock_guard lock(sessions_mutex_);
      const auto closed = disconnected_.find(events.get());
      const bool disconnected = closed != disconnected_.end() &&
          (closed->second.count("") || closed->second.count(file.remote_id));
      if (prepared && current() && !cancelled && !stopping_ && peer && events && events->IsActive() && !disconnected &&
          (!props || !props->closing_) && !file.remote_id.empty()) {
        started = session->Start(file.file_path, std::string(name.begin(), name.end()),
                                 file_transfer::Session::Clock::now(), wire, item.point.offset, verified);
        if (started) {
          rate = TransferRateSampler(std::chrono::steady_clock::now(), item.point.offset);
          senders_.emplace(wire, Sender{session, events, file.remote_id});
        }
      }
    }
    uint64_t previous = UINT64_MAX;
    auto progress = file_transfer::SendState{id, 0, 0,
        cancelled ? file_transfer::Status::Cancelled : file_transfer::Status::Failed};
    if (!started && current() && (!retry || prepared || cancelled) && (cancelled || file.requested_transfer.empty()) &&
        peer && events && (!props || !props->closing_) &&
        (props || owner_.IsAuthorizedController(file.remote_id))) {
      auto callback = events->EnterCallback();
      if (callback && events->DataAllowed()) {
        // A queued browser file already reserved a destination on the peer.
        // Release that reservation even though no data chunk was ever sent.
        const auto packet = EncodeFileCancel(wire, item.point.offset ? item.point.total : 0);
        const auto wire_id = events->WireId(file.remote_id);
        PeerSendReliableDataFrameToPeer(peer, packet.data(), packet.size(),
            file.file_label.c_str(), wire_id.data(), wire_id.size());
      }
    }
    if (started) {
      do {
        {
          std::lock_guard lock(state.file_transfer_list_mutex_);
          for (const auto& info : state.file_transfer_list_) if (info.file_id == id) {
            cancelled = info.status == FileTransferState::FileTransferStatus::Cancelling;
            break;
          }
        }
        if (cancelled) session->CancelSend();
        else if (stopping_ || !events->IsActive() || (props && (props->closing_ || props->view_only_))) session->Cancel();
        const bool pumped = session->Pump();
        progress = session->Snapshot();
        progress.id = id;  // UI identity survives a change of connection and wire ID.
        const auto now = std::chrono::steady_clock::now();
        // Keep progress responsive to every ACK, but sample even during stalls.
        if (progress.acknowledged != previous || rate.Due(now) ||
            progress.status != file_transfer::Status::Sending) {
          UpdateProgress(state, progress, rate.Update(now, progress.acknowledged));
          previous = progress.acknowledged;
        }
        if (progress.status != file_transfer::Status::Sending) break;
        if (!pumped) {
          std::unique_lock lock(wake_mutex_);
          wake_.wait_for(lock, std::chrono::milliseconds(5));
        }
      } while (true);
    }
    {
      std::lock_guard lock(sessions_mutex_);
      senders_.erase(wire);
    }
    {
      std::lock_guard lock(state.file_transfer_list_mutex_);
      for (auto& info : state.file_transfer_list_) if (info.file_id == id) {
        cancelled = progress.status == file_transfer::Status::Cancelled ||
            info.status == FileTransferState::FileTransferStatus::Cancelled ||
            info.status == FileTransferState::FileTransferStatus::Cancelling;
        info.status = progress.status == file_transfer::Status::Completed
            ? FileTransferState::FileTransferStatus::Completed
            : cancelled ? FileTransferState::FileTransferStatus::Cancelled
                        : FileTransferState::FileTransferStatus::Failed;
        info.verifying = false;
        info.receiver_at_limit = !cancelled &&
            std::string_view(progress.failure) == file_transfer::kIncomingLimitFailure;
        info.rates = {};
        if (info.status == FileTransferState::FileTransferStatus::Completed) info.sent_bytes = info.file_size;
        break;
      }
    }
    const std::string_view failure(progress.failure);
    const bool interrupted = failure == "interrupted" || failure == "ack_timeout" ||
        failure == "data_timeout" || failure == "transport";
    if (verified && started && !cancelled && !stopping_ &&
        (interrupted || failure == "verification")) {
      item.point.offset = progress.acknowledged;
      item.restart = failure == "verification";
      suspended_.Save(item);
    }
    if (retry && cancelled && current()) {
      suspended_.Discard(peer_key, file.resume_token);
      SendBrowser(file.remote_id, file_transfer::ResumeMessage("discard", file.resume_token, wire), events.get());
    }
    if (progress.status != file_transfer::Status::Completed) {
      if (!cancelled && progress.status == file_transfer::Status::Failed)
        LOG_WARN("File send failed: id={} reason={} acknowledged={} total={}", id,
                 started ? progress.failure : "start",
                 progress.acknowledged, progress.total);
      if (current() && !(verified && interrupted) && !file.requested_transfer.empty() && events && events->IsActive()) {
        SendBrowser(file.remote_id, {{"type", "file_browser"}, {"version", 1}, {"op", "file_result"},
            {"id", id}, {"file_id", id}, {"transfer_id", file.requested_transfer},
            {"status", cancelled || progress.status == file_transfer::Status::Cancelled ? "cancelled" : "failed"}}, events.get());
      }
      state.file_transfer_window_visible_ = false;
      state.file_sent_bytes_ = 0; state.file_total_bytes_ = 0;
      state.current_file_id_ = 0;
    } else state.file_transfer_window_visible_ = true;
    state.file_sending_ = false;
    // Only the worker advances the queue, after all sends for this file drained.
    ProcessQueue(props);
  }));
}

void FileTransferManager::UpdateProgress(FileTransferState& state,
    const file_transfer::SendState& progress, TransferRates rates) {
  state.file_sent_bytes_ = progress.acknowledged; state.file_total_bytes_ = progress.total;
  std::lock_guard lock(state.file_transfer_list_mutex_);
  for (auto& info : state.file_transfer_list_) if (info.file_id == progress.id) {
    info.verifying = progress.verifying;
    info.sent_bytes = progress.acknowledged; info.file_size = progress.total; info.rates = rates;
    break;
  }
}

bool FileTransferManager::CancelSend(uint32_t file_id) {
  using Status = FileTransferState::FileTransferStatus;
  const auto cancel = [file_id](FileTransferState& state) {
    std::lock_guard lock(state.file_transfer_list_mutex_);
    for (auto& info : state.file_transfer_list_) {
      if (info.file_id != file_id || info.receiving) continue;
      if (info.status != Status::Queued && info.status != Status::Sending) return false;
      info.status = info.status == Status::Queued ? Status::Cancelled : Status::Cancelling;
      info.rates = {};
      return true;
    }
    return false;
  };
  bool cancelled = cancel(global_state_);
  if (!cancelled) {
    std::shared_lock lock(owner_.remote_sessions_mutex_);
    for (const auto& [_, props] : owner_.remote_sessions_) {
      if (props && cancel(props->file_transfer_)) { cancelled = true; break; }
    }
  }
  if (cancelled) wake_.notify_all();
  return cancelled;
}

void FileTransferManager::HandleAck(const char* data, size_t size,
    PeerEventHandler* handler, const std::string& remote) {
  FileTransferAck ack{};
  if (!DecodeFileTransferAck(data, size, &ack)) return;
  std::shared_ptr<file_transfer::Session> session;
  {
    std::lock_guard lock(sessions_mutex_);
    const auto it = senders_.find(ack.file_id);
    if (it == senders_.end() || it->second.handler.get() != handler || it->second.remote != remote) return;
    session = it->second.session;
  }
  session->Ack(data, size);
  wake_.notify_all();
}

void FileTransferManager::UpdateReceiveProgress(
    const file_transfer::ReceiveState& progress,
    std::unordered_map<uint32_t, size_t>& notifications,
    const std::string& remote_id) {
  using Status = FileTransferState::FileTransferStatus;
  std::lock_guard lock(received_state_.file_transfer_list_mutex_);
  auto& files = received_state_.file_transfer_list_;
  auto found = notifications.find(progress.id);
  if (found == notifications.end()) {
    const auto reservation = reserved_rows_.find({remote_id, progress.id});
    if (reservation != reserved_rows_.end()) {
      found = notifications.emplace(progress.id, reservation->second).first;
      reserved_rows_.erase(reservation);
    }
  }
  if (found == notifications.end()) {
    FileTransferState::FileTransferInfo info;
    // Wire IDs can collide between peers or with outgoing transfers. Give each
    // reception a local notification identity from the same allocator as sends.
    info.file_id = file_transfer::Session::NextFileId();
    info.remote_id = remote_id;
    info.receiving = true;
    info.notify_locally = legacy_downloads_.erase({remote_id, progress.id}) != 0;
    info.wire_file_id = progress.id;
    found = notifications.emplace(progress.id, files.size()).first;
    files.push_back(std::move(info));
  }
  auto& info = files[found->second];
  rate_samples_.try_emplace(info.file_id, std::chrono::steady_clock::now(), info.sent_bytes);
  if (!progress.name.empty()) info.file_name = progress.name;
  if (progress.total || !info.file_size) info.file_size = progress.total;
  info.sent_bytes = progress.received;
  info.verifying = progress.verifying;
  switch (progress.status) {
    case file_transfer::ReceiveStatus::Receiving: info.status = Status::Receiving; break;
    case file_transfer::ReceiveStatus::Completed: info.status = Status::Completed; break;
    case file_transfer::ReceiveStatus::Failed:
      LOG_WARN("File receive failed: id={} reason={} received={} total={}", progress.id,
               progress.failure, progress.received, progress.total);
      info.receiver_at_limit = std::string_view(progress.failure) == file_transfer::kIncomingLimitFailure;
      info.status = Status::Failed;
      break;
    case file_transfer::ReceiveStatus::Cancelled: info.status = Status::Cancelled; break;
  }
  if (info.status != Status::Receiving) {
    info.rates = {};
    rate_samples_.erase(info.file_id);
    notifications.erase(found);
  }
}

std::shared_ptr<FileReceiver> FileTransferManager::ReceiverFor(
    PeerEventHandler* handler, const std::string& remote, std::filesystem::path* directory) {
  const auto props = owner_.FindRemoteSession(remote);
  MiniRtcPeerPtr* peer;
  std::shared_ptr<PeerEventHandler> events;
  {
    std::shared_lock lock(owner_.remote_sessions_mutex_);
    events = props ? props->peer_events_ : owner_.ControllerEventsLocked(remote);
    peer = events ? events->BoundPeer(props ? props->peer_ : owner_.peer_) : nullptr;
  }
  if (!peer || !events || events.get() != handler || (props && (props->closing_ || props->view_only_))) return {};
  std::shared_ptr<FileReceiver> receiver;
  std::filesystem::path default_directory;
  {
    std::lock_guard lock(sessions_mutex_);
    const auto closed = disconnected_.find(handler);
    if (stopping_ || (closed != disconnected_.end() &&
        (closed->second.count("") || closed->second.count(remote)))) return {};
    auto& entry = receivers_[handler][remote];
    if (!entry.session) {
      entry.session = std::make_shared<FileReceiver>(); entry.handler = events;
      entry.default_directory = entry.session->OutputDir();
      const auto resume_peer = ResumePeer(remote, handler);
      if (!resume_peer.empty()) ConfigureVerification(entry.session, remote, resume_peer);
      // The transfer engine serializes progress callbacks for this receiver.
      entry.session->SetOnReceiveProgress(
          [this, remote, notifications = std::unordered_map<uint32_t, size_t>{}]
          (const file_transfer::ReceiveState& progress) mutable {
            UpdateReceiveProgress(progress, notifications, remote);
          });
      entry.session->SetOnSendAck([this, peer, events, remote, props](const FileTransferAck& ack) {
        if (!props && !owner_.IsAuthorizedController(remote)) return -1;
        auto callback = events->EnterCallback();
        if (!callback || !events->DataAllowed()) return -1;
        const auto bytes = EncodeFileTransferAck(ack);
        const auto wire_id = events->WireId(remote);
        const int result = PeerSendReliableDataFrameToPeer(
            peer, bytes.data(), bytes.size(), kFileFeedbackStream,
            wire_id.data(), wire_id.size());
        if (result != 0 && ack.flags == 1)
          LOG_WARN("File completion ACK not accepted: id={} result={}", uint32_t(ack.file_id), result);
        return result == MiniRtcSendWouldBlock ? file_transfer::kRetryLater : result;
      });
    }
    receiver = entry.session;
    default_directory = entry.default_directory;
  }
  if (directory) {
    const auto configured = owner_.config_center_->GetFileTransferSavePath();
    *directory = configured.empty() ? default_directory : PathFromUtf8(configured);
  }
  return receiver;
}

void FileTransferManager::Receive(const char* data, size_t size,
    PeerEventHandler* handler, const std::string& remote) {
  if (!data || size < sizeof(FileChunkHeader) ||
      size > sizeof(FileChunkHeader) + UINT16_MAX + kFileChunkSize) return;
  std::filesystem::path directory;
  auto receiver = ReceiverFor(handler, remote, &directory);
  if (!receiver) return;
  {
    std::lock_guard lock(incoming_mutex_);
    if (stopping_) return;
    if (incoming_bytes_ + size <= 16 * 1024 * 1024 && incoming_.size() < 1024) {
      incoming_.push_back({receiver, std::move(directory), {data, data + size}});
      incoming_bytes_ += size;
      incoming_ready_.notify_one();
      return;
    }
  }
  // Several simultaneous transfers can exhaust the shared disk queue. Fail
  // this file explicitly and discard late chunks through its cancellation ID.
  FileChunkView chunk;
  if (DecodeFileChunk(data, size, &chunk)) {
    const auto cancel = EncodeFileCancel(chunk.header.file_id, chunk.header.total_size);
    receiver->OnData(cancel.data(), cancel.size());
  }
}

void FileTransferManager::WriteIncoming() {
  using Clock = std::chrono::steady_clock;
  auto next_poll = Clock::now() + std::chrono::seconds(1);
  for (;;) {
    IncomingChunk chunk;
    {
      std::unique_lock lock(incoming_mutex_);
      incoming_ready_.wait_until(lock, next_poll,
          [this] { return stopping_ || !incoming_.empty(); });
      if (stopping_) return;
      if (!incoming_.empty()) {
        chunk = std::move(incoming_.front());
        incoming_.pop_front();
        incoming_bytes_ -= chunk.bytes.size();
      }
    }
    if (chunk.receiver) {
      chunk.receiver->SetOutputDir(chunk.directory);
      chunk.receiver->OnData(chunk.bytes.data(), chunk.bytes.size());
    }
    if (Clock::now() >= next_poll) {
      PollReceivers();
      suspended_.Expire();
      next_poll = Clock::now() + std::chrono::seconds(1);
    }
  }
}

void FileTransferManager::Connected(PeerEventHandler* handler, const std::string& remote) {
  std::lock_guard lock(sessions_mutex_);
  if (remote.empty()) disconnected_.erase(handler);
  else if (const auto it = disconnected_.find(handler); it != disconnected_.end()) {
    it->second.erase(remote);
    if (it->second.empty()) disconnected_.erase(it);
  }
}

void FileTransferManager::Cancel(PeerEventHandler* handler, const std::string& remote) {
  if (!remote.empty() && !ResumePeer(remote, handler).empty())
    SendBrowser(remote, {{"type", "file_browser"}, {"version", 1}, {"op", "file_disconnect"}}, handler);
  CloseTransfers(handler, remote, false);
}

void FileTransferManager::Interrupt(PeerEventHandler* handler, const std::string& remote) {
  CloseTransfers(handler, remote, true);
}

void FileTransferManager::CloseTransfers(PeerEventHandler* handler, const std::string& remote, bool interrupted) {
  {
    std::lock_guard lock(browser_mutex_);
    for (auto it = browser_peers_.begin(); it != browser_peers_.end();) {
      if (it->second.get() == handler && (remote.empty() || it->first == remote)) {
        const auto cap = browser_capabilities_.find(it->first);
        if (cap != browser_capabilities_.end() && !cap->second.resume_peer.empty()) {
          const auto& peer = cap->second.resume_peer;
          if (interrupted) {
            for (const auto& item : suspended_.List(peer)) suspended_.Release(item);
          } else suspended_.Discard(peer);
        }
        DisconnectBrowser(it->first);
        it = browser_peers_.erase(it);
      } else ++it;
    }
  }
  std::lock_guard lock(sessions_mutex_);
  disconnected_[handler].insert(remote);
  for (auto& [id, sender] : senders_)
    if (sender.handler.get() == handler && (remote.empty() || sender.remote == remote)) {
      if (interrupted) sender.session->Interrupt();
      else sender.session->Cancel();
    }
  const auto it = receivers_.find(handler);
  if (it != receivers_.end()) {
    for (auto entry = it->second.begin(); entry != it->second.end();) {
      if (remote.empty() || entry->first == remote) {
        if (interrupted) entry->second.session->Interrupt();
        else entry->second.session->Cancel();
        entry = it->second.erase(entry);
      } else ++entry;
    }
    if (it->second.empty()) receivers_.erase(it);
  }
  wake_.notify_all();
}

void FileTransferManager::ArchiveSession(const std::shared_ptr<RemoteSession>& session) {
  using Status = FileTransferState::FileTransferStatus;
  auto& state = session->file_transfer_;
  std::scoped_lock lock(state.file_transfer_list_mutex_, received_state_.file_transfer_list_mutex_);
  for (const auto& file : state.file_transfer_list_) {
    if (!file.parent_id) continue;
    auto& saved = archived_uploads_[file.file_id];
    saved = file;
    if (saved.status != Status::Completed && saved.status != Status::Cancelled) saved.status = Status::Failed;
    saved.verifying = false;
    saved.rates = {};
  }
}

void FileTransferManager::PollReceivers() {
  std::vector<std::shared_ptr<FileReceiver>> receivers;
  {
    std::lock_guard lock(sessions_mutex_);
    for (const auto& [handler, peers] : receivers_)
      for (const auto& [remote, receiver] : peers) receivers.push_back(receiver.session);
  }
  for (const auto& receiver : receivers) receiver->Poll();
}

void FileTransferManager::Poll() {
  const auto now = std::chrono::steady_clock::now();
  std::lock_guard lock(received_state_.file_transfer_list_mutex_);
  for (auto& info : received_state_.file_transfer_list_) {
    if (const auto sample = rate_samples_.find(info.file_id); sample != rate_samples_.end())
      info.rates = sample->second.Update(now, info.sent_bytes);
  }
}

// Called with browser_mutex_ held, before the peer binding is removed or replaced.
void FileTransferManager::DisconnectBrowser(const std::string& remote) {
  browser_.Disconnect(remote);
  browser_access_.erase(remote);
  browser_capabilities_.erase(remote);
  std::lock_guard lock(received_state_.file_transfer_list_mutex_);
  for (auto& [_, task] : batches_) {
    if (task.remote_id != remote) continue;
    task.batch->disconnected = true;
    if (!task.batch->queued) {
      task.batch->queued = true;
      task.batch->error = "disconnected";
    }
  }
  std::erase_if(legacy_downloads_, [&](const auto& file) { return file.first == remote; });
  std::erase_if(reserved_rows_, [&](const auto& entry) {
    if (entry.first.first != remote) return false;
    auto& info = received_state_.file_transfer_list_[entry.second];
    // A resumed receiver can be interrupted before the first new chunk.
    // Its terminal progress callback still needs the original row binding.
    if (info.status == FileTransferState::FileTransferStatus::Receiving) return false;
    if (info.status == FileTransferState::FileTransferStatus::Queued)
      info.status = FileTransferState::FileTransferStatus::Failed;
    return true;
  });
}

void FileTransferManager::SetBrowserSupport(PeerEventHandler* handler,
    const std::string& remote, bool supported, HostPlatform platform, bool drag_sources,
    const std::string& run) {
  const auto props = owner_.FindRemoteSession(remote);
  const auto events = props ? props->peer_events_ : owner_.ControllerEvents(remote);
  if (!events || events.get() != handler || !events->DataAllowed()) return;
  std::lock_guard lock(browser_mutex_);
  if (const auto previous = browser_peers_.find(remote);
      previous != browser_peers_.end() && previous->second != events) {
    DisconnectBrowser(remote);
  }
  browser_peers_[remote] = events;
  std::string peer;
  if (supported && !run_id_.empty() && run.size() == 32) {
    const auto device = events->FileTransferDevice(remote);
    if (!device.empty()) peer = (props ? "target/" : "controller/") + device + "/" + run;
  }
  browser_capabilities_[remote] = {supported, platform, drag_sources, std::move(peer)};
}

FileTransferManager::BrowserStatus FileTransferManager::BrowserStatusFor(const std::string& remote) {
  std::lock_guard lock(browser_mutex_);
  const auto it = browser_capabilities_.find(remote);
  if (it == browser_capabilities_.end() || !it->second.supported)
    return BrowserStatus::Unavailable;
  if (const auto access = browser_access_.find(remote); access != browser_access_.end()) {
    if (access->second.opened) return BrowserStatus::Open;
    if (access->second.requested) return BrowserStatus::Requested;
  }
  return BrowserStatus::Available;
}

bool FileTransferManager::TakeBrowserReady(const std::string& remote, uint64_t generation) {
  std::lock_guard lock(browser_mutex_);
  const auto it = browser_access_.find(remote);
  if (it == browser_access_.end() || !it->second.refresh_pending ||
      browser_.Generation(remote) != generation) return false;
  it->second.refresh_pending = false;
  return true;
}

bool FileTransferManager::SupportsDragSources(const std::string& remote) {
  std::lock_guard lock(browser_mutex_);
  const auto it = browser_capabilities_.find(remote);
  return it != browser_capabilities_.end() && it->second.drag_sources;
}

bool FileTransferManager::OpenBrowser(const std::string& remote) {
  auto props = owner_.FindRemoteSession(remote);
  auto events = props ? props->peer_events_ : owner_.ControllerEvents(remote);
  if (!events || !events->DataAllowed() || owner_.unattended_host_ ||
      (props ? props->view_only_ || props->closing_ || !props->connection_established_
             : !owner_.IsAuthorizedController(remote))) return false;
  bool notify = false;
  {
    std::lock_guard lock(browser_mutex_);
    if (const auto previous = browser_peers_.find(remote);
        previous != browser_peers_.end() && previous->second != events) {
      DisconnectBrowser(remote);
    }
    browser_peers_[remote] = events;
    // Opening the legacy file picker authorizes a send, not disk browsing.
    if (const auto it = browser_capabilities_.find(remote);
        it != browser_capabilities_.end() && it->second.supported) {
      auto& access = browser_access_[remote];
      notify = props && access.requested && !access.opened;
      access.opened = true;
    }
  }
  // No RPC id: older peers ignore this optional hint. Send outside browser_mutex_.
  if (notify) SendBrowser(remote, {{"type", "file_browser"}, {"version", 1},
                                   {"op", "browser_ready"}}, events.get());
  return true;
}

std::string FileTransferManager::BeginBatch(const std::string& remote,
    const std::vector<std::string>& paths, bool download) {
  FileTransferState::FileTransferInfo task;
  task.remote_id = remote;
  task.receiving = download;
  task.file_id = file_transfer::Session::NextFileId();
  task.batch.emplace();
  if (!paths.empty()) {
    const auto& path = paths.front();
    const bool windows = path.starts_with("\\\\") || (path.size() > 1 && path[1] == ':');
    const auto slash = path.find_last_of(windows ? "/\\" : "/");
    task.file_name = path.substr(slash == std::string::npos ? 0 : slash + 1);
    if (paths.size() > 1) task.file_name += " +" + std::to_string(paths.size() - 1);
  }
  // Both peers can start their first copy simultaneously with the same local file ID.
  static const auto prefix = [] {
    std::random_device random;
    return std::to_string(random()) + "-" + std::to_string(random()) + "-";
  }();
  const auto key = prefix + std::to_string(task.file_id);
  std::lock_guard lock(received_state_.file_transfer_list_mutex_);
  batches_.emplace(key, std::move(task));
  return key;
}

bool FileTransferManager::Copy(const std::string& remote, const std::vector<std::string>& paths,
    const std::string& destination, bool download) {
  if (paths.empty()) return false;
  const auto key = BeginBatch(remote, paths, download);
  if (browser_.Copy(remote, paths, destination, download, key)) return true;
  ObserveTransfer(remote, {{"transfer_id", key}, {"ok", false}, {"error", "busy"}});
  return false;
}

bool FileTransferManager::CopyToPoint(const std::string& remote, std::vector<std::string> paths,
    int x, int y, FileBrowser::DropError error) {
  if (paths.empty()) return false;
  const auto key = BeginBatch(remote, paths, false);
  if (browser_.CopyToPoint(remote, std::move(paths), x, y, std::move(error), key)) return true;
  ObserveTransfer(remote, {{"transfer_id", key}, {"ok", false}, {"error", "busy"}});
  return false;
}

bool FileTransferManager::DownloadDrop(const std::string& remote, std::vector<std::string> paths,
    FileBrowser::DropTarget target, FileBrowser::DropError error) {
  if (paths.empty() || !BrowserConnected(remote)) return false;
  const auto key = BeginBatch(remote, paths, true);
  if (browser_.DownloadDrop(remote, std::move(paths), std::move(target), key, std::move(error))) return true;
  ObserveTransfer(remote, {{"transfer_id", key}, {"ok", false}, {"error", "busy"}});
  return false;
}

void FileTransferManager::ObserveTransfer(const std::string& remote, const FileBrowser::Json& message) {
  const auto key = message.find("transfer_id");
  if (key == message.end() || !key->is_string()) return;
  std::lock_guard lock(received_state_.file_transfer_list_mutex_);
  auto batch = batches_.find(key->get_ref<const std::string&>());
  if (batch == batches_.end() || batch->second.remote_id != remote) return;
  auto& task = batch->second;
  auto& summary = *task.batch;
  if (summary.disconnected) return;
  const auto op = message.value("op", std::string{});
  if (op == "notice" && !task.receiving) return;
  if (op == "prepare" && task.receiving && !message.contains("file_count")) {
    // Older senders can echo the request ID without supplying a manifest. Show actual
    // receive rows once bytes arrive, and keep background notifications on the initiator.
    summary.legacy = true;
    for (const auto& item : message.at("items")) {
      if (const auto wire = item.at("file_id").get<uint32_t>()) legacy_downloads_.emplace(remote, wire);
    }
    return;
  }
  if (op == "legacy" || summary.legacy) {
    // Peers that do not echo operation IDs still report ordinary per-file progress.
    rate_samples_.erase(task.file_id);
    batches_.erase(batch);
    return;
  }
  if (op == "plan" || op == "prepare") {
    if ((op == "prepare") != task.receiving) return;
    if (message.contains("file_count") && message["file_count"].is_number_unsigned() &&
        message["file_count"] <= 4096 && message.contains("total_bytes") &&
        message["total_bytes"].is_number_unsigned()) {
      summary.scanned = true;
      summary.files = message["file_count"].get<size_t>();
      task.file_size = message["total_bytes"].get<uint64_t>();
    }
    if (op == "prepare") {
      auto& files = received_state_.file_transfer_list_;
      for (const auto& item : message.at("items")) {
        const auto wire = item.at("file_id").get<uint32_t>();
        if (!wire) continue;
        FileTransferState::FileTransferInfo info;
        info.receiving = true;
        info.notify_locally = false;
        info.remote_id = remote;
        info.parent_id = task.file_id;
        info.file_id = file_transfer::Session::NextFileId();
        info.wire_file_id = wire;
        if (const auto name = item.find("name"); name != item.end() && name->is_string())
          info.file_name = name->get<std::string>();
        if (const auto size = item.find("size"); size != item.end() && size->is_number_unsigned())
          info.file_size = size->get<uint64_t>();
        reserved_rows_[{remote, wire}] = files.size();
        files.push_back(std::move(info));
      }
    }
  } else if (op == "enqueue_failed" && !task.receiving) {
    const auto id = message.at("file_id").get<uint32_t>();
    auto& file = archived_uploads_[id];
    file.file_id = id;
    file.file_name = message.at("name").get<std::string>();
    file.file_size = message.at("size").get<uint64_t>();
    file.remote_id = remote;
    file.parent_id = task.file_id;
    file.status = FileTransferState::FileTransferStatus::Failed;
  } else if (!message.value("ok", true)) {
    summary.error = message.value("error", "unknown");
    summary.queued = true;
  } else if (message.value("message", "") == "queued") {
    summary.queued = true;
  }
}

std::vector<FileTransferManager::FileTransferState::FileTransferInfo>
FileTransferManager::TransferTasks(const std::string& remote) {
  using Status = FileTransferState::FileTransferStatus;
  auto files = BrowserTransfers(remote);
  std::set<uint32_t> present;
  for (const auto& file : files) if (file.parent_id && !file.receiving) present.insert(file.file_id);
  std::map<uint32_t, FileTransferState::FileTransferInfo> groups;
  {
    std::lock_guard lock(received_state_.file_transfer_list_mutex_);
    for (const auto& [id, file] : archived_uploads_)
      if ((remote.empty() || file.remote_id == remote) && !present.count(id)) files.push_back(file);
    for (const auto& [_, batch] : batches_)
      if (!batch.batch->legacy && (remote.empty() || batch.remote_id == remote))
        groups.emplace(batch.file_id, batch);
  }
  AnnotateSuspended(remote, files);
  if (groups.empty()) return files;
  std::map<uint32_t, size_t> observed;
  for (const auto& file : files) {
    const auto found = groups.find(file.parent_id);
    if (found == groups.end()) continue;
    auto& group = found->second;
    auto& progress = *group.batch;
    ++observed[file.parent_id];
    if (!progress.scanned) group.file_size += file.file_size;
    group.sent_bytes += file.sent_bytes;
    if (progress.scanned && progress.files == 1) group.file_size = file.file_size;
    if (file.Transferring()) {
      ++progress.transferring;
      group.rates.current_bps += file.rates.current_bps;
      group.rates.eta_bps += file.rates.eta_bps;
      group.rates.stalled |= file.rates.stalled;
    }
    progress.waiting += file.status == Status::Queued;
    progress.cancelling += file.status == Status::Cancelling;
    progress.completed += file.status == Status::Completed;
    progress.failed += file.status == Status::Failed;
    group.receiver_at_limit |= file.receiver_at_limit;
    group.resumable |= file.resumable;
    group.can_restart |= file.can_restart;
    group.verifying |= file.verifying;
    progress.cancelled += file.status == Status::Cancelled;
    if (file.status == Status::Failed || file.status == Status::Cancelled ||
        file.status == Status::Cancelling)
      progress.skipped_bytes += file.RemainingBytes();
  }
  files.reserve(files.size() + groups.size());
  const auto now = std::chrono::steady_clock::now();
  std::lock_guard lock(received_state_.file_transfer_list_mutex_);
  for (auto& [id, group] : groups) {
    auto& progress = *group.batch;
    const auto count = observed[id];
    progress.files = std::max(progress.files, count);
    const auto finished = progress.completed + progress.failed + progress.cancelled;
    if (progress.error == "disconnected" && progress.scanned && count == progress.files)
      progress.error.clear();
    if (progress.disconnected && count < progress.files && progress.error.empty())
      progress.error = "disconnected";
    if (progress.queued && finished == count &&
        (finished == progress.files || !progress.error.empty())) {
      progress.failed += progress.files - count;
      group.status = !progress.error.empty() || progress.failed ? Status::Failed
          : progress.cancelled ? Status::Cancelled : Status::Completed;
    } else if (progress.transferring) {
      group.status = group.receiving ? Status::Receiving : Status::Sending;
    } else if (progress.cancelling) {
      group.status = Status::Cancelling;
    }
    // A sequence of small files can finish each file before its first rate sample.
    // Measure the whole batch across file boundaries, including idle intervals.
    if (progress.files > 1) {
      if (group.Transferring() || (group.status == Status::Queued && group.sent_bytes)) {
        auto& sample = rate_samples_.try_emplace(id, now, group.sent_bytes, group.rates).first->second;
        group.rates = sample.Update(now, group.sent_bytes);
      } else {
        rate_samples_.erase(id);
      }
    }
    files.push_back(std::move(group));
  }
  return files;
}

void FileTransferManager::CancelBrowserTransfer(const std::string& remote, uint32_t file_id) {
  for (const auto& info : BrowserTransfers(remote)) {
    if (info.file_id != file_id) continue;
    if (info.receiving) browser_.CancelTransfer(remote, info.wire_file_id);
    else CancelSend(file_id);
    return;
  }
}

bool FileTransferManager::BrowserConnected(const std::string& remote) {
  auto props = owner_.FindRemoteSession(remote);
  auto events = props ? props->peer_events_ : owner_.ControllerEvents(remote);
  if (!events || !events->DataAllowed() || owner_.unattended_host_ ||
      (props ? props->view_only_ || props->closing_ || !props->connection_established_
             : !owner_.IsAuthorizedController(remote))) return false;
  std::lock_guard lock(browser_mutex_);
  const auto it = browser_peers_.find(remote);
  return it != browser_peers_.end() && it->second == events;
}

bool FileTransferManager::SendBrowser(const std::string& remote, const FileBrowser::Json& message,
    PeerEventHandler* expected) {
  const auto data = message.dump(-1, ' ', false, FileBrowser::Json::error_handler_t::replace);
  return data.size() <= 60000 && SendBrowserFrame(remote, data.data(), data.size(),
      owner_.control_data_label_, expected);
}

bool FileTransferManager::SendBrowserFrame(const std::string& remote, const char* data, size_t size,
    const std::string& label, PeerEventHandler* expected) {
  if (!BrowserConnected(remote)) return false;
  auto props = owner_.FindRemoteSession(remote);
  std::shared_ptr<PeerEventHandler> events;
  { std::lock_guard lock(browser_mutex_); events = browser_peers_[remote]; }
  if (!events || (expected && expected != events.get())) return false;
  auto callback = events->EnterCallback();
  if (!callback || !events->DataAllowed()) return false;
  MiniRtcPeerPtr* peer = events->BoundPeer(props ? props->peer_ : owner_.peer_);
  if (!peer) return false;
  const auto wire_id = events->WireId(remote);
  return PeerSendReliableDataFrameToPeer(peer, data, size, label.c_str(), wire_id.data(), wire_id.size()) == 0;
}

void FileTransferManager::FinishRemoteFile(PeerEventHandler* handler, const std::string& remote,
    const FileBrowser::Json& message) {
  using Status = FileTransferState::FileTransferStatus;
  const auto key = message.find("transfer_id");
  const auto wire = message.find("file_id");
  const auto status = message.value("status", FileBrowser::Json{});
  if (key == message.end() || !key->is_string() || wire == message.end() ||
      !wire->is_number_unsigned() || *wire > UINT32_MAX || *wire == 0 ||
      (status != "failed" && status != "cancelled")) return;
  const auto id = wire->get<uint32_t>();
  size_t row;
  {
    std::lock_guard lock(received_state_.file_transfer_list_mutex_);
    const auto batch = batches_.find(key->get_ref<const std::string&>());
    if (batch == batches_.end() || !batch->second.receiving || batch->second.remote_id != remote) return;
    const auto& files = received_state_.file_transfer_list_;
    const auto file = std::find_if(files.rbegin(), files.rend(), [&](const auto& item) {
      return item.parent_id == batch->second.file_id && item.wire_file_id == id;
    });
    if (file == files.rend() || file->status == Status::Completed ||
        file->status == Status::Failed || file->status == Status::Cancelled) return;
    row = static_cast<size_t>(std::distance(files.begin(), file.base()) - 1);
  }
  // Cancelling the reserved receiver also removes any partially written file.
  // Its synchronous progress callback acquires the receive list lock.
  if (auto receiver = ReceiverFor(handler, remote)) receiver->CancelReceive(id);
  std::lock_guard lock(received_state_.file_transfer_list_mutex_);
  auto& file = received_state_.file_transfer_list_[row];
  if (file.status != Status::Completed) {
    file.status = status == "cancelled" ? Status::Cancelled : Status::Failed;
    file.rates = {};
  }
}

bool FileTransferManager::HandleBrowser(const char* data, size_t size,
    PeerEventHandler* handler, const std::string& remote) {
  if (!data || size > 60000 || std::string_view(data, size).find("file_browser") == std::string_view::npos)
    return false;
  auto message = FileBrowser::Json::parse(data, data + size, nullptr, false);
  if (!message.is_object() || message.value("type", FileBrowser::Json{}) != "file_browser") return false;
  auto props = owner_.FindRemoteSession(remote);
  auto events = props ? props->peer_events_ : owner_.ControllerEvents(remote);
  if (owner_.unattended_host_ || !events || events.get() != handler || !events->DataAllowed() ||
      (props ? props->view_only_ || props->closing_ || !props->connection_established_
             : !owner_.IsAuthorizedController(remote))) return true;
  bool opened;
  HostPlatform sender = HostPlatform::Unknown;
  const auto op = message.value("op", FileBrowser::Json{});
  {
    std::lock_guard lock(browser_mutex_);
    const auto previous = browser_peers_.find(remote);
    if (previous != browser_peers_.end() && previous->second != events) DisconnectBrowser(remote);
    browser_peers_[remote] = events;
    if (op == "presentation") {
      // Older browser builds synchronized window visibility. Ignore that
      // optional event: progress now belongs exclusively to the local sender.
      return true;
    }
    auto& access = browser_access_[remote];
    opened = access.opened;
    if (op == "browser_ready") {
      // The hint may arrive before the denied list reply reaches the UI.
      // It only prompts a new list request, never changes local permissions.
      if (!props && opened && message.value("version", FileBrowser::Json{}) == 1)
        access.refresh_pending = true;
      return true;
    }
    if (props && !opened && op == "list" && message.value("version", FileBrowser::Json{}) == 1 &&
        message.contains("id") && message["id"].is_number_unsigned() &&
        message["id"] > 0 && message["id"] <= UINT32_MAX)
      access.requested = true;
    if (const auto it = browser_capabilities_.find(remote); it != browser_capabilities_.end())
      sender = it->second.platform;
  }
  if (op == "file_resume") {
    HandleResume(remote, events, message, opened);
    return true;
  }
  if (op == "file_disconnect" && message.value("version", FileBrowser::Json{}) == 1 &&
      !ResumePeer(remote, handler).empty()) {
    CloseTransfers(handler, remote, false);
    return true;
  }
  // A controlled computer cannot browse the controller's disk until that
  // controller explicitly opens this peer's file manager in this connection.
  const bool drag_only = props && !opened;
  if (props && (op == "drop_directory" || op == "drag_sources" ||
      (drag_only && op != "reply" && op != "prepare" && op != "notice" && op != "file_result"))) {
    if (message.contains("id")) SendBrowser(remote,
        {{"op", "reply"}, {"id", message["id"]}, {"type", "file_browser"},
         {"version", 1}, {"ok", false}, {"error", "browser_not_open"}}, handler);
    return true;
  }
  if (op == "file_result") FinishRemoteFile(handler, remote, message);
  else browser_.Handle(remote, std::move(message), sender, drag_only);
  return true;
}

std::vector<FileTransferManager::FileTransferState::FileTransferInfo>
FileTransferManager::BrowserTransfers(const std::string& remote) {
  std::vector<FileTransferState::FileTransferInfo> result;
  const auto collect = [&](auto& state) {
    std::lock_guard lock(state.file_transfer_list_mutex_);
    for (const auto& info : state.file_transfer_list_)
      if (remote.empty() || info.remote_id == remote) result.push_back(info);
  };
  collect(global_state_); collect(received_state_);
  if (remote.empty()) {
    std::shared_lock lock(owner_.remote_sessions_mutex_);
    for (const auto& [_, props] : owner_.remote_sessions_) if (props) collect(props->file_transfer_);
  } else if (auto props = owner_.FindRemoteSession(remote)) collect(props->file_transfer_);
  return result;
}

}  // namespace crossdesk
