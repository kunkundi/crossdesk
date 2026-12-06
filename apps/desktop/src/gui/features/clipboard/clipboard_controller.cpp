#include "features/clipboard/clipboard_controller.h"

#include <SDL3/SDL_clipboard.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_events.h>

#include <cstring>
#include <shared_mutex>
#include <tuple>
#include <utility>

#include "rd_log.h"
#include "runtime/gui_runtime.h"
#include "web_clipboard_protocol.h"
#include "clipboard.h"

namespace crossdesk {
namespace {

bool ConnectedViewer(const gui_detail::RemoteSession& session) {
  return !session.closing_ && session.peer_ &&
         session.connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected;
}

ClipboardController::LocalUpdate PendingLocalUpdate() {
#if defined(__linux__) && !defined(__OHOS__)
  // Consume X11 notifications before enabling a recipient. Other active
  // recipients still need to see copies made while this device was paused.
  SDL_PumpEvents();
  SDL_Event event;
  bool changed = false;
  while (SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_EVENT_CLIPBOARD_UPDATE,
                        SDL_EVENT_CLIPBOARD_UPDATE) > 0)
    changed |= !event.clipboard.owner;
  if (changed) return ClipboardController::LocalUpdate::ExternalChange;
#endif
  return ClipboardController::LocalUpdate::Check;
}

} // namespace

struct ClipboardController::WebSession {
  std::weak_ptr<PeerEventHandler> events;
  web_clipboard::Assembler assembler;
  std::atomic<bool> ready{false};
};

ClipboardController::ClipboardController(GuiRuntime &owner) : owner_(owner) {}
ClipboardController::~ClipboardController() { Shutdown(); }

void ClipboardController::SetEventType(uint32_t event_type) {
  event_type_ = event_type;
}

uint32_t ClipboardController::event_type() const { return event_type_; }

uint64_t ClipboardController::CurrentChangeCount() {
#ifdef __OHOS__
  return 0;
#else
  return Clipboard::ChangeCount();
#endif
}

void ClipboardController::Initialize(bool sync_enabled) {
  text_sync_.Reset(sync_enabled ? CurrentChangeCount() : 0);
  oversized_text_bytes_ = 0;
  next_poll_ = {};
  last_files_.clear();
  local_files_ = false;
  deferred_file_session_.reset();

  sync_generation_.store(sync_enabled ? ++next_sync_generation_ : 0);
  events_enabled_.store(true, std::memory_order_release);
}

void ClipboardController::SetSyncEnabled(bool enabled) {
  if (enabled == (sync_generation_.load() != 0)) return;
  oversized_text_bytes_ = 0;
  last_files_.clear();
  local_files_ = false;
  deferred_file_session_.reset();
  if (enabled) {
    (void)PendingLocalUpdate();
    text_sync_.Reset(CurrentChangeCount());
    sync_generation_.store(++next_sync_generation_);
    HandleLocalUpdate(LocalUpdate::Check);
    return;
  }

  text_sync_.Reset(0);
  sync_generation_.store(0);
  ++clipboard_revision_;
  std::function<void(bool)> write;
  decltype(pending_reads_) reads;
  {
    std::lock_guard lock(pending_mutex_);
    pending_remote_text_.reset();
    pending_allowed_ = {};
    write.swap(pending_complete_);
    reads.swap(pending_reads_);
    pending_files_.reset();
  }
  if (write) write(false);
  for (auto& read : reads) read(std::nullopt);

  // Keep the negotiated channels, but finish outstanding requests and discard
  // partially assembled writes before the next generation starts.
  std::vector<std::tuple<std::string, std::shared_ptr<WebSession>, uint32_t>> interrupted;
  {
    std::lock_guard lock(web_sessions_mutex_);
    for (const auto& [remote, session] : web_sessions_) {
      if (const auto request = session->assembler.Cancel())
        interrupted.emplace_back(remote, session, request);
    }
  }
  for (const auto& [remote, session, request] : interrupted) {
    if (WebSessionActive(remote, session)) {
      const auto reply = web_clipboard::Frame(web_clipboard::kRejected, request);
      owner_.SendControllerData(remote, reply.data(), reply.size(), web_clipboard::kStream);
    }
  }
  RevokeFileOffers();
}

void ClipboardController::SetDeviceSyncEnabled(const std::string& device, bool enabled) {
  const bool global_enabled = sync_generation_.load() != 0;
  if (enabled && global_enabled) {
    bool has_disabled_target = false;
    {
      std::shared_lock lock(owner_.remote_sessions_mutex_);
      for (const auto& [_, session] : owner_.remote_sessions_) {
        if (session && session->device_preference_key_ == device &&
            !session->clipboard_sync_enabled_) {
          has_disabled_target = true;
          break;
        }
      }
    }
    if (has_disabled_target) {
      // Observe any copy made while this device was paused before re-enabling
      // it so other active recipients still see it while this device does not
      // receive retroactive text.
      HandleLocalUpdateInternal(PendingLocalUpdate(), /*allow_without_recipient=*/true);
    }
  }
  std::vector<std::string> revoke;
  {
    std::unique_lock lock(owner_.remote_sessions_mutex_);
    for (const auto& [id, session] : owner_.remote_sessions_) {
      if (session->device_preference_key_ != device) continue;
      const bool was_enabled = session->clipboard_sync_enabled_.exchange(enabled);
      if (!enabled) {
        ++session->input_generation_;
        if (deferred_file_session_.lock() == session) deferred_file_session_.reset();
        revoke.push_back(id);
      } else if (!was_enabled) {
        session->clipboard_synced_copy_id_ = text_sync_.current_copy_id();
      }
    }
  }
  for (const auto& id : revoke) RevokeSessionFileOffers(id);
  if (enabled) HandleLocalUpdate();
}

void ClipboardController::Shutdown() {
  sync_generation_.store(0);
  events_enabled_.store(false, std::memory_order_release);
  StopFiles();
  text_sync_.Reset(0);
  oversized_text_bytes_ = 0;
  {
    std::lock_guard lock(web_sessions_mutex_);
    web_sessions_.clear();
  }
  std::lock_guard<std::mutex> lock(pending_mutex_);
  pending_remote_text_.reset();
  pending_complete_ = {};
  pending_allowed_ = {};
  pending_reads_.clear();
}

bool ClipboardController::WebSessionActive(
    const std::string& remote_id, const std::shared_ptr<WebSession>& session) {
  if (!session || !events_enabled_.load(std::memory_order_acquire) ||
      !owner_.IsAuthorizedController(remote_id)) return false;
  const auto events = session->events.lock();
  if (!events || events != owner_.ControllerEvents(remote_id) ||
      !events->DataAllowed()) return false;
  std::lock_guard lock(web_sessions_mutex_);
  const auto found = web_sessions_.find(remote_id);
  return found != web_sessions_.end() && found->second == session;
}

void ClipboardController::ForgetWeb(const std::string& remote_id) {
  std::lock_guard lock(web_sessions_mutex_);
  web_sessions_.erase(remote_id);
}

void ClipboardController::ReceiveWeb(const char* data, size_t size,
                                      const std::string& remote_id,
                                      PeerEventHandler* source) {
  namespace clip = web_clipboard;
  if (!events_enabled_.load(std::memory_order_acquire) || owner_.unattended_host_ ||
      !owner_.IsAuthorizedController(remote_id) || !data ||
      size < clip::kHeaderBytes || size > clip::kHeaderBytes + clip::kChunkBytes)
    return;
  const auto events = owner_.ControllerEvents(remote_id);
  if (!events || events.get() != source || !events->DataAllowed()) return;
  const auto kind = clip::Read32(data), request = clip::Read32(data + 4);
  const bool hello = kind == clip::kHello && !request && size == clip::kHeaderBytes &&
                     clip::Read32(data + 8) == clip::kVersion && !clip::Read32(data + 12);
  std::shared_ptr<WebSession> session;
  std::string message;
  const auto generation = sync_generation_.load();
  {
    std::lock_guard lock(web_sessions_mutex_);
    if (!events_enabled_.load(std::memory_order_relaxed)) return;
    auto found = web_sessions_.find(remote_id);
    if (hello) {
      // A new application handshake also invalidates unfinished writes from
      // an earlier channel on the same controller connection.
      session = std::make_shared<WebSession>();
      session->events = events;
      web_sessions_[remote_id] = session;
    } else {
      if (found == web_sessions_.end() || found->second->events.lock() != events) return;
      session = found->second;
    }
    if (!hello && kind != clip::kRead && kind != clip::kClear) {
      if (!session->ready.load(std::memory_order_acquire) ||
          kind != clip::kText || !request) return;
      if (generation && generation == sync_generation_.load())
        message = session->assembler.Receive(std::string_view(data, size));
    }
  }
  if (hello) {
    if (!WebSessionActive(remote_id, session)) return;
    const auto ready = clip::Frame(clip::kReady, 0, clip::kVersion);
    if (owner_.SendControllerData(remote_id, ready.data(), ready.size(),
                                  clip::kStream) == 0)
      session->ready.store(true, std::memory_order_release);
    return;
  }
  if ((kind == clip::kRead || kind == clip::kClear) &&
      (!session->ready.load(std::memory_order_acquire) || !request ||
       size != clip::kHeaderBytes)) return;
  if (!generation || generation != sync_generation_.load()) {
    // One rejection per write even if it spans multiple transport frames.
    if ((kind != clip::kText || !clip::Read32(data + 12) || !message.empty()) &&
        WebSessionActive(remote_id, session)) {
      const auto rejected = clip::Frame(clip::kRejected, request);
      owner_.SendControllerData(remote_id, rejected.data(), rejected.size(), clip::kStream);
    }
    return;
  }
  if (kind == clip::kRead) {
    const auto send = [this, remote_id, session](const std::string& frame) {
      return WebSessionActive(remote_id, session) &&
          owner_.SendControllerData(remote_id, frame.data(), frame.size(), clip::kStream) == 0;
    };
    if (!QueueRead(generation, [send, request](std::optional<std::string> text) {
      if (!text) send(clip::Frame(clip::kRejected, request));
      else if (text->empty()) send(clip::Frame(clip::kEmpty, request));
      else if (!clip::SendText(*text, request, 16 * 1024, send))
        send(clip::Frame(clip::kRejected, request));
    })) send(clip::Frame(clip::kRejected, request));
    return;
  }
  if (kind == clip::kClear) message = clip::Frame(clip::kText, request);
  if (message.empty()) return;
  const std::weak_ptr<WebSession> weak = session;
  auto allowed = [this, remote_id, weak] {
    return WebSessionActive(remote_id, weak.lock());
  };
  auto complete = [this, remote_id, request, allowed](bool applied) {
    if (!allowed()) return;
    const auto ack = clip::Frame(applied ? clip::kApplied : clip::kRejected, request);
    owner_.SendControllerData(remote_id, ack.data(), ack.size(), clip::kStream);
  };
  message.erase(0, clip::kHeaderBytes);
  if (!TryQueueRemoteText(generation, std::move(message), {}, complete, std::move(allowed)))
    complete(false);
}

int ClipboardController::SendToController(const std::string& remote_id,
                                          const std::string& text) {
  std::shared_ptr<WebSession> session;
  {
    std::lock_guard lock(web_sessions_mutex_);
    const auto found = web_sessions_.find(remote_id);
    if (found != web_sessions_.end()) session = found->second;
  }
  if (!session) {
    const auto events = owner_.ControllerEvents(remote_id);
    return SendNativeText(remote_id, events.get(), text, [&](std::string_view packet) {
      return owner_.SendControllerData(remote_id, packet.data(), packet.size(),
                                       owner_.clipboard_label_.c_str());
    });
  }
  if (text.size() > web_clipboard::kMaxTextBytes) {
    ReportTextError(remote_id, text.size(), web_clipboard::kMaxTextBytes);
    return 0;
  }
  if (!session->ready.load(std::memory_order_acquire)) return 0;
  // Framing belongs to CrossDesk. Keep each complete packet within 16 KiB.
  return web_clipboard::SendText(text, 0, 16 * 1024,
      [this, &remote_id, &session](const std::string& frame) {
        return WebSessionActive(remote_id, session) &&
               owner_.SendControllerData(remote_id, frame.data(), frame.size(),
                                        web_clipboard::kStream) == 0;
      }) ? 0 : -1;
}

void ClipboardController::ReceiveNativeText(const char* data, size_t size, const std::string& remote,
    PeerEventHandler& source, const std::shared_ptr<gui_detail::RemoteSession>& viewer) {
  const auto generation = sync_generation_.load();
  if (!generation || !data) return;
  if (viewer && !viewer->CanSyncClipboard()) {
    if (size > 0) {
      LOG_DEBUG("Ignore remote clipboard text ({} bytes): sync_enabled={}, focused={}",
                size, viewer->clipboard_sync_enabled_.load(),
                viewer->clipboard_focused_.load());
    }
    return;
  }
  if (!viewer && !owner_.IsAuthorizedController(remote)) return;
  const auto input = viewer ? viewer->input_generation_.load() : 0;
  auto value = source.ClipboardText().Receive(remote, {data, size}, generation, input);
  if (value.text.empty()) return;
  auto allowed = [this, remote, viewer, input, connection = value.connection] {
    return !connection.expired() && (viewer ? viewer->input_generation_.load() == input
                                            : owner_.IsAuthorizedController(remote));
  };
  TryQueueRemoteText(generation, std::move(value.text), viewer ? remote : std::string{},
                     {}, std::move(allowed));
}

bool ClipboardController::TryQueueRemoteText(uint64_t generation, std::string text,
                                             const std::string& remote_id,
                                             std::function<void(bool)> complete,
                                             std::function<bool()> allowed) {
  if (!generation || !events_enabled_.load() || (text.empty() && !complete)) return false;
  const auto session =
      remote_id.empty() ? nullptr : owner_.FindRemoteSession(remote_id);
  const auto input_generation = session ? session->input_generation_.load() : 0;
  std::function<void(bool)> superseded;
  {
    std::lock_guard<std::mutex> lock(pending_mutex_);
    if (generation != sync_generation_.load() || !events_enabled_.load() ||
        (!remote_id.empty() && (!session || !session->CanSyncClipboard() ||
                                input_generation != session->input_generation_.load()))) {
      return false;
    }
    // Only the newest clipboard value matters. Replacing it also bounds the
    // amount of memory a busy or malicious peer can queue.
    pending_remote_text_ = std::move(text);
    pending_remote_id_ = remote_id;
    pending_session_ = session;
    pending_generation_ = input_generation;
    superseded = std::move(pending_complete_);
    pending_complete_ = std::move(complete);
    pending_allowed_ = std::move(allowed);
  }
  if (superseded) superseded(false);

  SDL_Event event{};
  event.type = event_type_;
  if (event_type_ != 0 && !SDL_PushEvent(&event)) {
    // MainLoop also drains the pending value after its wait timeout.
    LOG_WARN("Failed to wake SDL loop for remote clipboard text: {}",
             SDL_GetError());
  }
  return true;
}

bool ClipboardController::QueueRead(uint64_t generation,
                                    std::function<void(std::optional<std::string>)> complete) {
  {
    std::lock_guard lock(pending_mutex_);
    if (generation != sync_generation_.load() || !events_enabled_.load() || pending_reads_.size() >= 32) return false;
    pending_reads_.push_back(std::move(complete));
  }
  SDL_Event event{};
  event.type = event_type_;
  if (event_type_) SDL_PushEvent(&event);
  return true;
}

void ClipboardController::ApplyPendingRemoteText() {
  if (!sync_generation_.load()) {
    return;
  }
  ApplyPendingWrite();
  ApplyPendingFiles();
  std::deque<std::function<void(std::optional<std::string>)>> reads;
  {
    std::lock_guard lock(pending_mutex_);
    reads.swap(pending_reads_);
  }
  if (!reads.empty()) {
    char* value = SDL_GetClipboardText();
    const std::optional<std::string> text = value ? std::optional<std::string>{value} : std::nullopt;
    SDL_free(value);
    for (auto& complete : reads) complete(text);
  }
}

void ClipboardController::ApplyPendingWrite() {
  std::optional<std::string> pending_text;
  std::string source_id;
  std::weak_ptr<gui_detail::RemoteSession> source_session;
  uint64_t generation = 0;
  std::function<void(bool)> complete;
  std::function<bool()> allowed;
  {
    std::lock_guard<std::mutex> lock(pending_mutex_);
    pending_text.swap(pending_remote_text_);
    source_id.swap(pending_remote_id_);
    source_session.swap(pending_session_);
    generation = pending_generation_;
    complete.swap(pending_complete_);
    allowed.swap(pending_allowed_);
  }
  std::shared_ptr<gui_detail::RemoteSession> props;
  if (!source_id.empty()) {
    props = owner_.FindRemoteSession(source_id);
    if (!props || props != source_session.lock() ||
        !props->CanSyncClipboard() ||
        props->input_generation_.load() != generation) {
      if (complete) complete(false);
      return;
    }
  }
  if (!pending_text || (allowed && !allowed())) {
    if (complete) complete(false);
    return;
  }

  // Always apply remote writes: the local OS clipboard may have changed since
  // the last poll, even when the received text still matches the last copy.
  // Keep remote viewer writes shareable so switching focus to another remote
  // stream forwards the text without echoing back to the origin session.
  const bool shareable = !source_id.empty();
  const uint64_t copy_id =
      WriteLocalText(std::move(*pending_text), source_id, shareable);
  if (copy_id != 0 && props) {
    props->clipboard_synced_copy_id_ = copy_id;
  }
  if (complete) complete(copy_id != 0);
}

bool ClipboardController::SetLocalTextWithoutSync(std::string text) {
  return WriteLocalText(std::move(text), {}, /*shareable=*/false) != 0;
}

uint64_t ClipboardController::WriteLocalText(std::string text,
                                             const std::string& origin_peer,
                                             bool shareable) {
  ClearFileOffer();
  if (!SDL_SetClipboardText(text.c_str())) {
    LOG_ERROR("Failed to write clipboard text: {}", SDL_GetError());
    return 0;
  }

  // Record the write before SDL delivers its clipboard update event.
  const uint64_t copy_id = text_sync_.RecordWrite(
      CurrentChangeCount(), std::move(text), origin_peer, shareable);
  oversized_text_bytes_ = 0;
  ++clipboard_revision_;
  last_files_.clear();
  local_files_ = false;
  deferred_file_session_.reset();
  SendLocalFiles(true);
  return copy_id;
}

bool ClipboardController::HasLocalRecipient() {
  {
    std::shared_lock lock(owner_.remote_sessions_mutex_);
    for (const auto& [_, session] : owner_.remote_sessions_) {
      if (!session || !session->clipboard_sync_enabled_ || !ConnectedViewer(*session)) continue;
      // A file offer can still be pasted after focus or control moves away.
      if (local_files_ || file_offer_ || session->clipboard_focused_) return true;
      if (session->stream_window_open_ && session->last_focused_stream_ &&
          session->control_mouse_) return true;
    }
  }
  for (const auto& id : owner_.ConnectedControllers())
    if (owner_.IsAuthorizedController(id)) return true;
  return false;
}

void ClipboardController::HandleLocalUpdate(LocalUpdate update) {
  HandleLocalUpdateInternal(update, /*allow_without_recipient=*/false);
}

void ClipboardController::HandleLocalUpdateInternal(LocalUpdate update,
                                                    bool allow_without_recipient) {
  if (!sync_generation_.load()) return;
  bool external_change = false;
#ifndef __OHOS__
  external_change = (update == LocalUpdate::ExternalChange);
#endif

  if (!allow_without_recipient && !HasLocalRecipient()) {
    if (external_change && CurrentChangeCount() == 0) {
      text_sync_.MarkZeroChangeExternalCopy();
    }
    if (local_files_) {
      local_files_ = false;
      deferred_file_session_.reset();
      SendLocalFiles(true);
    }
    next_poll_ = {};
    return;
  }

  const auto now = std::chrono::steady_clock::now();
  if (update == LocalUpdate::Poll && !allow_without_recipient && now < next_poll_) return;
  const uint64_t change = CurrentChangeCount();
  // SDL notifications and focus changes bypass the fallback delay. Backends
  // without a sequence number only resample occasionally for missed events.
  const auto poll_interval = change ? std::chrono::milliseconds(250) : std::chrono::seconds(2);
  next_poll_ = now + poll_interval;
  if (text_sync_.IsUnchanged(change)) {
    if (local_files_) SendLocalFiles(false);
    else SyncCurrentTextToFocusedViewers();
    return;
  }
  const bool baseline = text_sync_.IsBaseline(change);
#ifndef __OHOS__
  if (file_offer_) {
    if (Clipboard::OwnsFileOffer(file_offer_->offer)) {
      text_sync_.ObserveNonText(change);
      return;
    }
    ClearFileOffer();
    ++clipboard_revision_;
  }
  auto snapshot = Clipboard::GetFiles();
  if (!snapshot) return;
  auto files = std::move(*snapshot);
  if (!files.empty()) {
    oversized_text_bytes_ = 0;
    const bool changed = files != last_files_ || change != 0 || external_change;
    text_sync_.ObserveNonText(change);
    if (changed) {
      if (!baseline) ++clipboard_revision_;
      last_files_ = std::move(files);
      local_files_ = !baseline;
      deferred_file_session_.reset();
    }
    if (!baseline) SendLocalFiles(changed);
    return;
  }
#endif
  if (!last_files_.empty()) {
    ++clipboard_revision_;
    last_files_.clear();
    local_files_ = false;
    deferred_file_session_.reset();
    SendLocalFiles(true);
  }
  if (!SDL_HasClipboardText()) {
    oversized_text_bytes_ = 0;
    if (text_sync_.ObserveNonText(change)) ++clipboard_revision_;
    return;
  }

  char *clipboard_text = SDL_GetClipboardText();
  if (!clipboard_text) {
    LOG_WARN("Failed to read local clipboard text: {}", SDL_GetError());
    return;
  }

  const size_t bytes = std::strlen(clipboard_text);
  if (bytes > ClipboardTextChannels::kMaxTextBytes) {
    SDL_free(clipboard_text);
    text_sync_.ObserveNonText(change);
    if (!baseline && (change != 0 || external_change || bytes != oversized_text_bytes_)) {
      ++clipboard_revision_;
      ReportTextError({}, bytes, ClipboardTextChannels::kMaxTextBytes);
    }
    oversized_text_bytes_ = bytes;
    return;
  }
  oversized_text_bytes_ = 0;
  std::string text(clipboard_text, bytes);
  SDL_free(clipboard_text);
  const auto observed = text_sync_.ObserveText(
      change, std::move(text), external_change, ClipboardTextChannels::kMaxTextBytes);
  if (!observed.changed) {
    SyncCurrentTextToFocusedViewers();
    return;
  }

  ++clipboard_revision_;
  if (bytes == 0) return;

  if (observed.should_broadcast) {
    SendToPeers(text_sync_.current_text());
  }
}

int ClipboardController::SendNativeText(const std::string& remote, PeerEventHandler* events,
    const std::string& text, const std::function<int(std::string_view)>& send) {
  if (!events) return -1;
  using Result = ClipboardTextChannels::SendResult;
  const auto result = events->ClipboardText().Send(remote, text,
      [&](std::string_view packet) { return send(packet) == 0; });
  if (result == Result::PeerLimit) ReportTextError(remote, text.size(), kMaxClipboardBytes);
  if (result == Result::TooLarge) ReportTextError({}, text.size(), ClipboardTextChannels::kMaxTextBytes);
  return result == Result::Failed ? -1 : 0;
}

int ClipboardController::SendToViewer(const gui_detail::RemoteSession& viewer,
                                     const std::string& text) {
  return SendNativeText(viewer.remote_id_, viewer.peer_events_.get(), text,
      [&](std::string_view packet) {
        return MiniRtcSendReliableDataFrame(viewer.peer_, packet.data(), packet.size(),
                                            viewer.clipboard_label_.c_str());
      });
}

int ClipboardController::SyncCurrentTextToFocusedViewers() {
  if (!text_sync_.HasShareableText()) {
    return 0;
  }
  const auto& text = text_sync_.current_text();
  if (text.size() > ClipboardTextChannels::kMaxTextBytes) {
    return 0;
  }

  int last_error = 0;
  const uint64_t copy_id = text_sync_.current_copy_id();
  std::shared_lock lock(owner_.remote_sessions_mutex_);
  for (const auto& [remote_id, props] : owner_.remote_sessions_) {
    if (!props || !props->CanSyncClipboard() || !ConnectedViewer(*props)) {
      continue;
    }
    if (!text_sync_.ShouldSyncToViewer(remote_id, props->clipboard_synced_copy_id_)) {
      continue;
    }
    const int ret = SendToViewer(*props, text);
    if (ret != 0) {
      ReportTextError(remote_id, text.size(), 0);
      last_error = ret;
      continue;
    }
    props->clipboard_synced_copy_id_ = copy_id;
  }
  return last_error;
}

int ClipboardController::SendToPeers(const std::string& text) {
  int last_error = SyncCurrentTextToFocusedViewers();

  for (const auto& id : owner_.ConnectedControllers()) {
    if (!owner_.IsAuthorizedController(id)) continue;
    const int ret = SendToController(id, text);
    if (ret != 0) {
      ReportTextError(id, text.size(), 0);
      last_error = ret;
    }
  }
  return last_error;
}

void ClipboardController::ReportTextError(const std::string& remote, size_t bytes, size_t limit) {
  const auto revision = clipboard_revision_.load();
  std::lock_guard lock(file_progress_mutex_);
  if (text_notice_revision_ == revision) return;
  text_notice_revision_ = revision;
  LOG_WARN("Clipboard text not sent: bytes={}, limit={}", bytes, limit);
  Notification notice;
  notice.id = ++next_file_progress_id_;
  notice.started = notice.updated = std::chrono::steady_clock::now();
  notice.transfer.status = file_transfer::ReceiveStatus::Failed;
  notice.text_error = TextSyncError{remote, bytes, limit};
  text_notice_ = std::move(notice);
}

std::optional<ClipboardController::Notification> ClipboardController::NotificationSnapshot() {
  std::lock_guard lock(file_progress_mutex_);
  if (text_notice_) return text_notice_;
  return file_progress_;
}

void ClipboardController::DismissNotification(uint64_t id) {
  std::lock_guard lock(file_progress_mutex_);
  if (text_notice_ && text_notice_->id == id) {
    text_notice_.reset();
    return;
  }
  if (!file_progress_ || file_progress_->id != id) return;
  dismissed_file_progress_id_ = id;
  file_progress_.reset(); file_progress_session_.reset();
}

} // namespace crossdesk
