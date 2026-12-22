#include "clipboard_controller.h"

#include <SDL3/SDL_clipboard.h>
#include <algorithm>
#include <shared_mutex>

#include "clipboard.h"
#include "rd_log.h"
#include "runtime/gui_runtime.h"

namespace crossdesk {

struct ClipboardController::FileSession {
  std::weak_ptr<PeerEventHandler> events;
  std::weak_ptr<gui_detail::RemoteSession> viewer;
  bool controlling = false;
  std::atomic<bool> image_ack{false};
  std::atomic<bool> file_paste{false};
  std::shared_ptr<ClipboardFileTransfer::ImageReceipt> image_receipt;  // UI thread
  std::unique_ptr<ClipboardFileTransfer> transfer;
};

bool ClipboardController::FileSessionActive(const std::string& remote,
                                            const std::shared_ptr<FileSession>& session) {
  if (!session || !events_enabled_.load() || owner_.unattended_host_) return false;
  const auto events = session->events.lock();
  if (!events || !events->DataAllowed()) return false;
  if (session->controlling) {
    const auto viewer = session->viewer.lock();
    if (!viewer || viewer->closing_ || owner_.FindRemoteSession(remote) != viewer ||
        viewer->peer_events_ != events) return false;
  } else if (!owner_.IsAuthorizedController(remote) || owner_.ControllerEvents(remote) != events) {
    return false;
  }
  std::lock_guard lock(file_sessions_mutex_);
  const auto found = file_sessions_.find(remote);
  return found != file_sessions_.end() && found->second == session;
}

bool ClipboardController::CanReceiveFileOffer(const gui_detail::RemoteSession& viewer,
                                               [[maybe_unused]] bool image) const {
  if (!viewer.IsFileClipboardTarget() || !viewer.clipboard_sync_enabled_ ||
      viewer.view_only_ || viewer.closing_ ||
      viewer.connection_status_ != MiniRtcConnectionConnected) return false;
  if (viewer.clipboard_focused_) return true;
#ifndef _WIN32
  if (!image) return false;
#endif
  // Users can switch to a local app while a screenshot is still encoding.
  // An intervening local copy or a different captured session always wins.
  return released_file_session_.lock().get() == &viewer &&
         std::chrono::steady_clock::now() <= file_release_deadline_ &&
         file_revision_on_release_ == clipboard_revision_.load() && file_sequence_on_release_ &&
         file_sequence_on_release_ == LocalChangeCount();
}

void ClipboardController::SetFileSupport(const std::string& remote, PeerEventHandler* source,
                                         bool supported, bool folders, bool image_ack, bool file_paste) {
#ifndef __OHOS__
  if (!events_enabled_.load() || owner_.unattended_host_) return;
  const auto viewer = owner_.FindRemoteSession(remote);
  const auto events = viewer ? viewer->peer_events_ : owner_.ControllerEvents(remote);
  if (!events || events.get() != source || !events->DataAllowed()) return;
  std::shared_ptr<FileSession> previous;
  {
    std::lock_guard lock(file_sessions_mutex_);
    if (!events_enabled_.load()) return;
    auto& slot = file_sessions_[remote];
    if (supported && slot && slot->events.lock() == events) {
      slot->image_ack = image_ack;
      slot->file_paste = file_paste;
      return;
    }
    previous = std::move(slot);
    if (!supported) file_sessions_.erase(remote);
    else {
      auto session = std::make_shared<FileSession>();
      session->image_ack = image_ack;
      session->file_paste = file_paste;
      session->events = events; session->viewer = viewer; session->controlling = bool(viewer);
      const std::weak_ptr<FileSession> weak = session;
      session->transfer = std::make_unique<ClipboardFileTransfer>(
          [this, remote, weak](const std::string& packet) {
            const auto session = weak.lock();
            const bool revoke = ClipboardFileTransfer::IsRevocation(packet);
            if ((!sync_generation_.load() && !revoke) || !FileSessionActive(remote, session)) return -1;
            const auto events = session->events.lock();
            if (!events) return -1;
            auto callback = events->EnterCallback();
            if (!callback || !events->DataAllowed()) return -1;
            int result;
            if (session->controlling) {
              const auto viewer = session->viewer.lock();
              std::shared_lock lock(owner_.remote_sessions_mutex_);
              if (!viewer || viewer->closing_ || !viewer->peer_ ||
                  (!revoke && (viewer->view_only_ || !viewer->clipboard_sync_enabled_))) return -1;
              result = MiniRtcSendReliableDataFrame(viewer->peer_, packet.data(), packet.size(),
                                                    kClipboardFilesStream);
            } else {
              result = owner_.SendControllerData(remote, packet.data(), packet.size(), kClipboardFilesStream);
            }
            return result == MiniRtcSendWouldBlock ? file_transfer::kRetryLater : result;
          }, [this, remote, weak](bool image) -> std::optional<uint64_t> {
            const auto session = weak.lock();
            if (!FileSessionActive(remote, session)) return {};
            std::lock_guard lock(pending_mutex_);
            if (session->controlling) {
              const auto viewer = session->viewer.lock();
              if (!viewer || !CanReceiveFileOffer(*viewer, image)) return {};
            }
            if (!sync_generation_.load()) return {};
            return clipboard_revision_.load();
          }, [this, remote, weak](std::shared_ptr<ClipboardFilePromise> offer,
                                  uint64_t revision, uint32_t token) {
            const auto session = weak.lock();
            if (!FileSessionActive(remote, session)) { offer->Cancel(); return; }
            const std::weak_ptr<ClipboardFilePromise> pending_offer = offer;
            offer->SetRequest([weak, pending_offer, token] {
              const auto session = weak.lock();
              if (session && session->transfer->Current(token)) session->transfer->Paste(token);
              else if (const auto offer = pending_offer.lock()) offer->Cancel();
            });
            std::optional<PendingFiles> previous;
            {
              std::lock_guard lock(pending_mutex_);
              if (!sync_generation_.load() || !session->transfer->Current(token)) {
                offer->Cancel();
                return;
              }
              previous.swap(pending_files_);
              pending_files_ = PendingFiles{remote, weak, std::move(offer), revision, token};
            }
            if (previous) if (const auto old = previous->session.lock())
              old->transfer->CancelReceive(previous->token);
          }, ClipboardFileTransfer::Progress{},
          [this, weak, token = uint32_t{}, id = uint64_t{}]
              (const ClipboardFileTransfer::ReceiveProgress& progress) mutable {
            // Clipboard images share the file channel but never replace a file notification.
            if (progress.image) return;
            if (token != progress.token) {
              token = progress.token; id = ++next_file_progress_id_;
            }
            std::lock_guard lock(file_progress_mutex_);
            if (id <= dismissed_file_progress_id_ || (file_progress_ && file_progress_->id > id)) return;
            const auto now = std::chrono::steady_clock::now();
            if (!file_progress_ || file_progress_->id != id)
              file_progress_ = Notification{id, progress, now, now};
            else {
              if (file_progress_->transfer.status != progress.status) file_progress_->updated = now;
              file_progress_->transfer = progress;
            }
            file_progress_session_ = weak;
          }, folders);
      slot = std::move(session);
    }
  }
  if (previous) previous->transfer->Stop();
#endif
}

void ClipboardController::ReceiveFiles(const char* data, size_t size, const std::string& remote,
                                       PeerEventHandler* source) {
  const auto generation = sync_generation_.load();
  if (!generation) return;
  std::shared_ptr<FileSession> session;
  {
    std::lock_guard lock(file_sessions_mutex_);
    const auto found = file_sessions_.find(remote);
    if (found != file_sessions_.end()) session = found->second;
  }
  if (!FileSessionActive(remote, session) || session->events.lock().get() != source) return;
  std::lock_guard lock(file_sessions_mutex_);
  if (session->controlling) {
    const auto viewer = session->viewer.lock();
    if (!viewer || !viewer->clipboard_sync_enabled_) return;
  }
  if (sync_generation_.load() == generation) session->transfer->Receive(data, size);
}

std::shared_ptr<ClipboardFileTransfer::ImageReceipt> ClipboardController::ImageReceiptFor(
    const std::shared_ptr<gui_detail::RemoteSession>& viewer) {
  std::lock_guard lock(file_sessions_mutex_);
  const auto it = file_sessions_.find(viewer->remote_id_);
  if (it == file_sessions_.end() || it->second->viewer.lock() != viewer || !it->second->image_ack)
    return {};
  return it->second->image_receipt;
}

void ClipboardController::SendLocalFiles(bool changed, uint64_t copy_sequence) {
  if (!sync_generation_.load()) return;
  std::vector<std::pair<std::string, std::shared_ptr<FileSession>>> sessions;
  {
    std::lock_guard lock(file_sessions_mutex_);
    for (const auto& entry : file_sessions_) sessions.push_back(entry);
  }
  for (const auto& [remote, session] : sessions) {
    if (!FileSessionActive(remote, session)) {
      {
        std::lock_guard lock(file_sessions_mutex_);
        const auto found = file_sessions_.find(remote);
        if (found != file_sessions_.end() && found->second == session) file_sessions_.erase(found);
      }
      session->transfer->Stop();
      continue;
    }
    const auto viewer = session->viewer.lock();
    if (session->controlling && (!viewer || !viewer->clipboard_sync_enabled_)) continue;
    if (changed) {
      session->image_receipt.reset();
      session->transfer->Copy({});
    }
    if (!local_files_ || (last_files_.empty() && !last_image_)) continue;
    if (viewer) {
      if (!viewer->IsFileClipboardTarget() || !viewer->control_mouse_ || viewer->view_only_) {
        if (deferred_file_session_.lock() == viewer) deferred_file_session_.reset();
        continue;
      }
#ifdef _WIN32
      // A clipboard manager can turn a remote screenshot into a local file.
      // Route by the sequence at capture boundaries, even if the read was delayed.
      const auto expired = expired_reads_.find(viewer->device_preference_key_);
      if (last_image_ && changed && expired != expired_reads_.end() && expired->second == copy_sequence)
        continue;
      if (!last_image_ && changed && (copy_sequence == file_sequence_on_release_ ||
          (file_sequence_on_capture_ && copy_sequence != *file_sequence_on_capture_)))
        continue;
#endif
      if (!viewer->clipboard_focused_) {
        if (changed) deferred_file_session_ = viewer;
        continue;
      }
      if (!changed && deferred_file_session_.lock() != viewer) continue;
      const bool receipt = last_image_ ? session->image_ack.load() : session->file_paste.load();
      session->image_receipt = session->transfer->Copy(
          last_files_, last_image_, receipt ? clipboard_revision_.load() : 0);
      deferred_file_session_.reset();
    } else if (changed) session->transfer->Copy(last_files_, last_image_);
  }
}

std::shared_ptr<ClipboardWriteReceipt> ClipboardController::RequestFilePaste() {
  const auto viewer = owner_.FindRemoteSession(owner_.controlled_remote_id_);
  if (!viewer || !viewer->IsFileClipboardTarget() || !viewer->CanSyncClipboard() ||
      viewer->view_only_ || !viewer->control_mouse_) return {};
  std::lock_guard lock(file_sessions_mutex_);
  const auto it = file_sessions_.find(viewer->remote_id_);
  if (it == file_sessions_.end() || it->second->viewer.lock() != viewer || !it->second->file_paste)
    return {};
  return it->second->transfer->PrepareFilePaste(clipboard_revision_.load());
}

bool ClipboardController::FilePasteCurrent(const ClipboardWriteReceipt& receipt, uint64_t sequence) {
  if (!SyncEnabled() || !local_files_ || receipt.revision != clipboard_revision_.load()) return false;
#ifdef _WIN32
  return sequence == LocalChangeCount();
#else
  return sequence == receipt.revision && (!sampled_change_ || *sampled_change_ == LocalChangeCount());
#endif
}

void ClipboardController::UpdateFilePaste() {
#if defined(_WIN32) || defined(__APPLE__)
  if (!file_offer_ || file_offer_->offer->IsImage()) return;
  const auto session = file_offer_->session.lock();
  if (!session || session->controlling) return;
  const auto token = file_offer_->token;
  auto request = session->transfer->IncomingFilePaste(token);
  using State = ClipboardWriteReceipt::State;
  if (!request || request->state != State::Pending) return;
  const auto& offer = file_offer_->offer;
  const auto current = [&] {
    return session->transfer->Current(token) && offer->valid() &&
           Clipboard::OwnsFileOffer(offer) && FileSessionActive(file_offer_->remote, session);
  };
  if (!current()) { request->state = State::Rejected; return; }
  if (request != file_paste_) {
    file_paste_ = request;
    publish_deadline_ = {};
    paste_target_ = Clipboard::CaptureFilePasteTarget();
    if (paste_target_.file_manager) {
      // Let Explorer request streams or Finder copy its marker as usual.
      request->state = State::Applied;
      return;
    }
    const auto& entries = offer->entries();
    if (!paste_target_.still_focused ||
        std::any_of(entries.begin(), entries.end(), [](const auto& entry) { return entry.directory; }) ||
        !offer->Request()) {
      request->state = State::Rejected;
      offer->ReportPasteFailure();
      return;
    }
  }
  const auto files = offer->ReadyFiles();
  if (!files) return;
  if (!paste_target_.still_focused() || !current()) {
    request->state = State::Rejected;
    return;
  }
  if (!Clipboard::PublishCachedFiles(offer, files->paths)) {
    // Another application can briefly hold the Windows clipboard open.
    const auto now = std::chrono::steady_clock::now();
    if (publish_deadline_ == std::chrono::steady_clock::time_point{})
      publish_deadline_ = now + std::chrono::seconds(1);
    if (now < publish_deadline_ && current()) return;
    request->state = State::Rejected;
    offer->ReportPasteFailure();
    return;
  }
  sampled_change_ = LocalChangeCount();
  if (!cached_pastes_.empty() && cached_pastes_.back().files == files) cached_pastes_.pop_back();
  cached_pastes_.push_back({std::chrono::steady_clock::now() + std::chrono::minutes(10), files});
  if (cached_pastes_.size() > 16) cached_pastes_.pop_front();
  request->state = current() && paste_target_.still_focused() ? State::Applied : State::Rejected;
#endif
}

void ClipboardController::ApplyPendingFiles() {
#ifndef __OHOS__
  ShowFilePasteFailure();
  std::optional<PendingFiles> pending;
  { std::lock_guard lock(pending_mutex_); pending.swap(pending_files_); }
  if (!pending) {
    if (file_offer_ && (!file_offer_->offer->valid() ||
        !FileSessionActive(file_offer_->remote, file_offer_->session.lock()))) ClearFileOffer();
    return;
  }
  // Replacing an offer cancels its promise before the UI sees the new one.
  // Clearing it now would advance the OS sequence and reject the replacement.
  const auto session = pending->session.lock();
  const auto reject = [&] { if (session) session->transfer->CancelReceive(pending->token); };
#ifdef _WIN32
  // This also protects the first local copy before polling has a baseline.
  if (pending->queued_sequence != Clipboard::ChangeCount()) { reject(); return; }
#endif
  // Observe a local copy even when SDL has not delivered its notification yet.
  HandleLocalUpdate();
  if (!FileSessionActive(pending->remote, session)) { reject(); return; }
  std::lock_guard commit_lock(pending_mutex_);
  if (session->controlling) {
    const auto viewer = session->viewer.lock();
    if (!viewer || !viewer->IsFileClipboardTarget() ||
        !viewer->control_mouse_ || !viewer->clipboard_sync_enabled_ || viewer->view_only_) {
      reject(); return;
    }
    if (pending->offer->IsImage() && !CanReceiveFileOffer(*viewer, true)) { reject(); return; }
#ifdef _WIN32
    if (!pending->offer->IsImage() && !CanReceiveFileOffer(*viewer, false)) { reject(); return; }
#endif
  }
#ifdef _WIN32
  // A busy clipboard may have prevented HandleLocalUpdate from sampling a
  // newer local copy. Keep that copy even when its formats are still locked.
  if (const auto sequence = Clipboard::ChangeCount(); sequence && sampled_change_ != sequence) {
    reject();
    return;
  }
#endif
  if (pending->revision != clipboard_revision_.load() ||
      !session->transfer->Current(pending->token)) { reject(); return; }
  ClearFileOffer();
  Clipboard::FileOfferError error = Clipboard::FileOfferError::PublishFailed;
  if (!Clipboard::SetFileOffer(pending->offer, &error)) {
    LOG_WARN("Failed to publish clipboard file offer");
    pending->offer->Cancel();
    if (!pending->offer->IsImage()) {
      std::lock_guard lock(file_progress_mutex_);
      const auto now = std::chrono::steady_clock::now();
      Notification notice;
      notice.id = ++next_file_progress_id_;
      notice.transfer.token = pending->token;
      notice.transfer.status = file_transfer::ReceiveStatus::Failed;
      notice.started = notice.updated = now;
      notice.offer_error = error;
      file_progress_ = notice;
      file_progress_session_ = session;
    }
    session->transfer->CancelReceive(pending->token);
    return;
  }
  ++clipboard_revision_;
  if (pending->offer->IsImage()) session->transfer->Published(pending->token);
  last_image_ = {};
  last_files_.clear();
  last_text_.clear(); local_files_ = false;
  deferred_file_session_.reset(); pending_text_devices_.clear();
  file_offer_ = std::move(pending);
#endif
}

void ClipboardController::ShowFilePasteFailure() {
  if (!file_offer_ || !file_offer_->offer->TakePasteFailure()) return;
  const auto now = std::chrono::steady_clock::now();
  std::lock_guard lock(file_progress_mutex_);
  Notification notice;
  notice.id = ++next_file_progress_id_;
  notice.started = notice.updated = now;
  notice.transfer.token = file_offer_->token;
  notice.transfer.status = file_transfer::ReceiveStatus::Failed;
  notice.paste_failed = true;
  const auto& entries = file_offer_->offer->entries();
  if (entries.size() == 1) notice.transfer.name = entries.front().name;
  file_progress_ = std::move(notice);
  file_progress_session_ = file_offer_->session;
}

void ClipboardController::ClearFileOffer() {
#ifndef __OHOS__
  if (!file_offer_) return;
#if defined(_WIN32) || defined(__APPLE__)
  file_paste_.reset();
  paste_target_ = {};
#endif
  ShowFilePasteFailure();
  if (!file_offer_->offer->IsImage() && file_offer_->offer->failed()) {
    std::lock_guard lock(file_progress_mutex_);
    if (file_progress_ && file_progress_->transfer.token == file_offer_->token &&
        file_progress_session_.lock() == file_offer_->session.lock()) {
      file_progress_->transfer.status = file_transfer::ReceiveStatus::Failed;
      file_progress_->updated = std::chrono::steady_clock::now();
    }
  }
  if (const auto session = file_offer_->session.lock())
    session->transfer->CancelReceive(file_offer_->token);
  // A withdrawal can precede the replacement by an entire image encode.
  // Absorb our own clear, or the next poll treats it as a newer local copy
  // and rejects the replacement queued between those two ticks.
  const bool owned_image = file_offer_->offer->IsImage() && Clipboard::OwnsFileOffer(file_offer_->offer);
  file_offer_->offer->Cancel();
  Clipboard::ClearFileOffer();
  if (owned_image && sampled_change_) sampled_change_ = LocalChangeCount();
  file_offer_.reset();
#endif
}

void ClipboardController::RevokeSessionFileOffers(const std::string& remote) {
  {
    std::lock_guard lock(pending_mutex_);
    if (auto viewer = released_file_session_.lock(); viewer && viewer->remote_id_ == remote)
      released_file_session_.reset();
  }
  std::shared_ptr<FileSession> session;
  {
    std::lock_guard lock(file_sessions_mutex_);
    const auto it = file_sessions_.find(remote);
    if (it != file_sessions_.end()) session = it->second;
  }
  if (session) {
    session->image_receipt.reset();
    session->transfer->Revoke();
  }
  if (file_offer_ && file_offer_->remote == remote) ClearFileOffer();
}

void ClipboardController::RevokeFileOffers() {
  std::vector<std::shared_ptr<FileSession>> sessions;
  {
    std::lock_guard lock(file_sessions_mutex_);
    for (const auto& [_, session] : file_sessions_) sessions.push_back(session);
  }
  for (const auto& session : sessions) session->transfer->Revoke();
  ClearFileOffer();
}

void ClipboardController::StopFiles() {
  ClearFileOffer();
#if defined(_WIN32) || defined(__APPLE__)
  cached_pastes_.clear();
#endif
  std::unordered_map<std::string, std::shared_ptr<FileSession>> sessions;
  { std::lock_guard lock(file_sessions_mutex_); sessions.swap(file_sessions_); }
  for (const auto& [_, session] : sessions) session->transfer->Stop();
  { std::lock_guard lock(pending_mutex_); pending_files_.reset(); }
  {
    std::lock_guard lock(file_progress_mutex_);
    file_progress_.reset();
    file_progress_session_.reset();
  }
}

void ClipboardController::CancelFileReceive(uint64_t id) {
  std::shared_ptr<FileSession> session;
  uint32_t token = 0;
  {
    std::lock_guard lock(file_progress_mutex_);
    if (!file_progress_ || file_progress_->id != id ||
        file_progress_->transfer.status != file_transfer::ReceiveStatus::Receiving) return;
    session = file_progress_session_.lock(); token = file_progress_->transfer.token;
  }
  if (file_offer_ && file_offer_->token == token && file_offer_->session.lock() == session)
    file_offer_->offer->Cancel();
  if (session) session->transfer->CancelReceive(token);
}

}  // namespace crossdesk
