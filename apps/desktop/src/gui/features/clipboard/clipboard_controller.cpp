#include "features/clipboard/clipboard_controller.h"

#include <SDL3/SDL_clipboard.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_events.h>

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

void ClipboardController::SetInputCaptured(bool captured) {
#ifdef _WIN32
  if (captured == file_sequence_on_capture_.has_value()) return;
  if (captured) {
    file_sequence_on_capture_ = Clipboard::ChangeCount();
  } else {
    file_sequence_on_release_ = Clipboard::ChangeCount();
    file_sequence_on_capture_.reset();
  }
#endif
}

void ClipboardController::Initialize(bool sync_enabled) {
  sampled_change_.reset();
  next_poll_ = {};
  last_text_.clear();
  deferred_local_session_.reset();
  last_files_.clear();
  local_files_ = false;
  deferred_file_session_.reset();

  sync_generation_.store(sync_enabled ? ++next_sync_generation_ : 0);
  events_enabled_.store(true, std::memory_order_release);
}

void ClipboardController::SetSyncEnabled(bool enabled) {
  if (enabled == (sync_generation_.load() != 0)) return;
  sampled_change_.reset();
  last_text_.clear();
  last_files_.clear();
  local_files_ = false;
  deferred_local_session_.reset();
  deferred_file_session_.reset();
  if (enabled) {
    const auto update = PendingLocalUpdate();
    sync_generation_.store(++next_sync_generation_);
    HandleLocalUpdate(update);
    return;
  }

  sync_generation_.store(0);
  ++clipboard_revision_;
  std::function<void(bool)> write;
  decltype(pending_reads_) reads;
  {
    std::lock_guard lock(pending_mutex_);
    if (pending_write_) write = std::move(pending_write_->complete);
    pending_write_.reset();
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
  if (enabled) HandleLocalUpdate(PendingLocalUpdate());
  std::vector<std::string> revoke;
  {
    std::unique_lock lock(owner_.remote_sessions_mutex_);
    for (const auto& [id, session] : owner_.remote_sessions_) {
      if (session->device_preference_key_ != device) continue;
      session->clipboard_sync_enabled_ = enabled;
      if (!enabled) {
        ++session->input_generation_;
        if (deferred_local_session_.lock() == session) deferred_local_session_.reset();
        if (deferred_file_session_.lock() == session) deferred_file_session_.reset();
        revoke.push_back(id);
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
  deferred_local_session_.reset();
  {
    std::lock_guard lock(web_sessions_mutex_);
    web_sessions_.clear();
  }
  std::lock_guard<std::mutex> lock(pending_mutex_);
  pending_write_.reset();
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
  if (viewer && data && size == web_clipboard::kHeaderBytes) {
    const auto kind = web_clipboard::Read32(data);
    if (kind == web_clipboard::kApplied || kind == web_clipboard::kRejected) {
      if (!web_clipboard::Read32(data + 8) && !web_clipboard::Read32(data + 12))
        source.ClipboardText().Acknowledge(remote, web_clipboard::Read32(data + 4),
                                           kind == web_clipboard::kApplied);
      return;
    }
  }
  const auto generation = sync_generation_.load();
  if (!data || (viewer && !viewer->CanSyncClipboard()) ||
      (!viewer && !owner_.IsAuthorizedController(remote))) return;
  auto reply = [this, remote, handler = &source](uint32_t id, bool applied) {
    if (!id || !owner_.IsAuthorizedController(remote)) return;
    auto events = owner_.ControllerEvents(remote);
    if (!events || events.get() != handler || !events->DataAllowed()) return;
    const auto packet = web_clipboard::Frame(applied ? web_clipboard::kApplied : web_clipboard::kRejected, id);
    owner_.SendControllerData(remote, packet.data(), packet.size(), owner_.clipboard_label_.c_str());
  };
  if (!generation) {
    if (!viewer && size >= web_clipboard::kHeaderBytes && web_clipboard::Read32(data) == web_clipboard::kText &&
        web_clipboard::Read32(data + 12) == 0)
      reply(web_clipboard::Read32(data + 4), false);
    return;
  }
  const auto input = viewer ? viewer->input_generation_.load() : 0;
  auto value = source.ClipboardText().Receive(remote, {data, size}, generation, input);
  if (value.text.empty()) return;
  auto allowed = [this, remote, viewer, input, connection = value.connection] {
    return !connection.expired() && (viewer ? viewer->input_generation_.load() == input
                                            : owner_.IsAuthorizedController(remote));
  };
  std::function<void(bool)> complete;
  if (!viewer && value.request) {
    complete = [reply, id = value.request, connection = value.connection](bool applied) {
      if (!connection.expired()) reply(id, applied);
    };
  }
  if (!TryQueueRemoteText(generation, std::move(value.text), viewer ? remote : std::string{},
                          complete, std::move(allowed)) && complete) complete(false);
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
    if (pending_write_) superseded = std::move(pending_write_->complete);
    pending_write_ = PendingWrite{std::move(text), remote_id, session, input_generation,
                                  std::move(complete), std::move(allowed)};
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
#ifdef _WIN32
    const auto text = Clipboard::TryGetText();
#else
    char* value = SDL_GetClipboardText();
    const std::optional<std::string> text = value ? std::optional<std::string>{value} : std::nullopt;
    SDL_free(value);
#endif
    for (auto& complete : reads) complete(text);
  }
}

void ClipboardController::ApplyPendingWrite() {
  std::optional<PendingWrite> write;
  {
    std::lock_guard lock(pending_mutex_);
    if (!pending_write_) return;
#ifdef _WIN32
    if (std::chrono::steady_clock::now() < pending_write_->retry_at) return;
#endif
    write.swap(pending_write_);
  }
  if (!write->remote_id.empty()) {
    auto props = owner_.FindRemoteSession(write->remote_id);
    if (!props || props != write->session.lock() || !props->CanSyncClipboard() ||
        props->input_generation_.load() != write->input_generation) {
      if (write->complete) write->complete(false);
      return;
    }
  }
  if (write->allowed && !write->allowed()) {
    if (write->complete) write->complete(false);
    return;
  }

  // Always apply remote writes: the local OS clipboard may have changed since
  // the last poll, even when the received text still matches last_text_.
#ifdef _WIN32
  const auto change = Clipboard::ChangeCount();
  uint64_t sequence = 0;
  const auto result = Clipboard::TrySetText(write->text, write->retry_change, &sequence);
  const bool written = result == Clipboard::TextWriteResult::Written;
  if (written) {
    ClearFileOffer();
    RecordLocalText(std::move(write->text), sequence);
  } else if (result == Clipboard::TextWriteResult::Busy) {
    if (!write->retry_change) write->retry_change = change;
    write->retry_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
    std::lock_guard lock(pending_mutex_);
    if (!pending_write_) {
      write.swap(pending_write_);
      return;
    }
  } else if (result == Clipboard::TextWriteResult::Failed) {
    LOG_ERROR("Failed to write Windows clipboard text");
  }
#else
  const bool written = SetLocalTextWithoutSync(std::move(write->text));
#endif
  if (write->complete) write->complete(written);
}

bool ClipboardController::SetLocalTextWithoutSync(std::string text) {
  ClearFileOffer();
  uint64_t sequence = 0;
#ifdef _WIN32
  if (Clipboard::TrySetText(text, std::nullopt, &sequence) != Clipboard::TextWriteResult::Written)
    return false;
#else
  if (!SDL_SetClipboardText(text.c_str())) {
    LOG_ERROR("Failed to write clipboard text: {}", SDL_GetError());
    return false;
  }
#ifndef __OHOS__
  sequence = Clipboard::ChangeCount();
#endif
#endif
  RecordLocalText(std::move(text), sequence);
  return true;
}

void ClipboardController::RecordLocalText(std::string text, uint64_t sequence) {
  // Suppress our write before SDL delivers its update. A later OS sequence
  // with the same bytes is a new copy.
  sampled_change_ = sequence;
  last_text_ = std::move(text);
  ++clipboard_revision_;
  last_files_.clear(); local_files_ = false;
  deferred_file_session_.reset();
  SendLocalFiles(true);
  deferred_local_session_.reset();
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
  if (!sync_generation_.load()) return;
  if (!HasLocalRecipient()) {
    if (sampled_change_) {
      sampled_change_.reset();
      last_files_.clear();
      last_text_.clear();
      local_files_ = false;
      deferred_file_session_.reset();
      deferred_local_session_.reset();
      SendLocalFiles(true);
    }
    next_poll_ = {};
    return;
  }

  const auto now = std::chrono::steady_clock::now();
  if (update == LocalUpdate::Poll && now < next_poll_) return;
  uint64_t change = 0;
#ifndef __OHOS__
  change = Clipboard::ChangeCount();
#endif
  // SDL notifications and focus changes bypass the fallback delay. Backends
  // without a sequence number only resample occasionally for missed events.
  const auto poll_interval = change ? std::chrono::milliseconds(250) : std::chrono::seconds(2);
  next_poll_ = now + poll_interval;
  if (change && sampled_change_ == change) {
    if (local_files_) SendLocalFiles(false);
    else SendDeferredLocalText();
    return;
  }
  const bool baseline = !sampled_change_;
#ifndef __OHOS__
  if (file_offer_) {
    if (Clipboard::OwnsFileOffer(file_offer_->offer)) {
      sampled_change_ = change;
      return;
    }
    ClearFileOffer();
    ++clipboard_revision_;
  }
  auto file_sequence = change;
#ifdef _WIN32
  auto snapshot = Clipboard::GetFiles(&file_sequence);
#else
  auto snapshot = Clipboard::GetFiles();
#endif
  if (!snapshot) return;
  auto files = std::move(*snapshot);
  if (!files.empty()) {
    oversized_text_bytes_ = 0;
    const bool changed = files != last_files_ || change != sampled_change_ ||
        (change == 0 && update == LocalUpdate::ExternalChange);
    sampled_change_ = file_sequence;
    if (changed) {
      if (!baseline) ++clipboard_revision_;
      last_files_ = std::move(files); last_text_.clear(); local_files_ = !baseline;
      deferred_local_session_.reset(); deferred_file_session_.reset();
    }
    if (!baseline) SendLocalFiles(changed, change);
    return;
  }
#endif
  if (!last_files_.empty()) {
    ++clipboard_revision_;
    last_files_.clear(); local_files_ = false; deferred_file_session_.reset();
    SendLocalFiles(true);
  }
  std::string_view text;
#ifdef _WIN32
  // SDL returns an empty string when another process has the clipboard open.
  // Leave the sequence unsampled so the next poll can retry the same copy.
  const auto clipboard_text = Clipboard::TryGetText();
  if (!clipboard_text) return;
  text = *clipboard_text;
#else
  std::unique_ptr<char, decltype(&SDL_free)> clipboard_text(nullptr, SDL_free);
  if (SDL_HasClipboardText()) {
    clipboard_text.reset(SDL_GetClipboardText());
    if (!clipboard_text) {
      LOG_WARN("Failed to read local clipboard text: {}", SDL_GetError());
      return;
    }
    text = clipboard_text.get();
  }
#endif
  const bool new_copy = change ? change != sampled_change_ : update == LocalUpdate::ExternalChange;
  if (text.empty()) {
    oversized_text_bytes_ = 0;
    sampled_change_ = change;
    // A new image or other non-text format supersedes queued file offers too.
    if (!baseline && (new_copy || !last_text_.empty())) ++clipboard_revision_;
    last_text_.clear();
    deferred_local_session_.reset();
    return;
  }

  const size_t bytes = text.size();
  sampled_change_ = change;
  if (bytes > ClipboardTextChannels::kMaxTextBytes) {
    if (!baseline && (new_copy || bytes != oversized_text_bytes_)) {
      ++clipboard_revision_;
      ReportTextError({}, bytes, ClipboardTextChannels::kMaxTextBytes);
    }
    oversized_text_bytes_ = bytes;
    last_text_.clear();
    deferred_local_session_.reset();
    return;
  }
  oversized_text_bytes_ = 0;
  const bool repeated_copy = !baseline && new_copy &&
      (change || text_notice_revision_ == clipboard_revision_.load());
  if (text == last_text_ && !repeated_copy) {
    SendDeferredLocalText();
    return;
  }

  // Record the value before sending. Duplicate SDL notifications and a
  // remote write of the same value must not create a clipboard feedback loop.
  last_text_.assign(text);
  deferred_local_session_.reset();
  if (baseline) return;
  ++clipboard_revision_;
  if (last_text_.empty()) return;

  SendToPeers(last_text_);
}

void ClipboardController::SendDeferredLocalText() {
  const auto session = deferred_local_session_.lock();
  if (!session) {
    return;
  }

  std::shared_lock lock(owner_.remote_sessions_mutex_);
  const auto current = owner_.remote_sessions_.find(session->remote_id_);
  if (current == owner_.remote_sessions_.end() || current->second != session ||
      !ConnectedViewer(*session) || !session->clipboard_sync_enabled_ ||
      !session->stream_window_open_ || !session->last_focused_stream_ ||
      !session->control_mouse_) {
    deferred_local_session_.reset();
    return;
  }
  if (!session->clipboard_focused_) {
    return;
  }

  const int ret = SendToViewer(*session, last_text_);
  if (ret != 0) {
    ReportTextError(session->remote_id_, last_text_.size(), 0);
    return;
  }
  deferred_local_session_.reset();
}

int ClipboardController::SendNativeText(const std::string& remote, PeerEventHandler* events,
    const std::string& text, const std::function<int(std::string_view)>& send, uint32_t request) {
  if (!events) return -1;
  using Result = ClipboardTextChannels::SendResult;
  const auto result = events->ClipboardText().Send(remote, text,
      [&](std::string_view packet) { return send(packet) == 0; }, request);
  if (result == Result::PeerLimit) ReportTextError(remote, text.size(), kMaxClipboardBytes);
  if (result == Result::TooLarge) ReportTextError({}, text.size(), ClipboardTextChannels::kMaxTextBytes);
  return result == Result::Failed || (request && result != Result::Sent) ? -1 : 0;
}

int ClipboardController::SendToViewer(const gui_detail::RemoteSession& viewer,
                                     const std::string& text) {
  auto events = viewer.peer_events_;
  if (!events) return -1;
  auto receipt = events->ClipboardText().StartWrite(viewer.remote_id_, clipboard_revision_.load());
  const int result = SendNativeText(viewer.remote_id_, events.get(), text,
      [&](std::string_view packet) {
        return MiniRtcSendReliableDataFrame(viewer.peer_, packet.data(), packet.size(),
                                            viewer.clipboard_label_.c_str());
      }, receipt ? receipt->id : 0);
  if (result && receipt) receipt->state = ClipboardTextChannels::WriteState::Rejected;
  return result;
}

ClipboardController::PasteSample ClipboardController::PreparePaste(bool sample_local) {
  const auto generation = sync_generation_.load();
  const auto session = owner_.FindRemoteSession(owner_.controlled_remote_id_);
  if (!generation || !session || !session->CanSyncClipboard()) return {};
  if (sample_local) HandleLocalUpdate(PendingLocalUpdate());
#ifdef _WIN32
  if (sampled_change_ != Clipboard::ChangeCount()) return {{}, true, generation};
#endif
  const auto events = session->peer_events_;
  auto receipt = events && !last_text_.empty()
      ? events->ClipboardText().LastWrite(session->remote_id_, clipboard_revision_.load()) : nullptr;
  return {std::move(receipt), false, generation};
}

void ClipboardController::ReportPasteFailure() {
  ReportTextError(owner_.controlled_remote_id_, last_text_.size(), 0);
}

void ClipboardController::SendToPeers(const std::string& text) {
  std::shared_lock lock(owner_.remote_sessions_mutex_);
  for (const auto &[remote_id, props] : owner_.remote_sessions_) {
    if (!props || !props->clipboard_sync_enabled_ || !ConnectedViewer(*props)) {
      continue;
    }
    if (!props->clipboard_focused_) {
      // Copying in another local app temporarily releases keyboard control.
      // Keep this copy for the same selected stream, without sharing it with
      // background windows or DeskHub previews.
      if (props->stream_window_open_ && props->last_focused_stream_ && props->control_mouse_) {
        deferred_local_session_ = props;
      }
      continue;
    }

    if (SendToViewer(*props, text) != 0)
      ReportTextError(remote_id, text.size(), 0);
  }

  lock.unlock();
  for (const auto& id : owner_.ConnectedControllers()) {
    if (owner_.IsAuthorizedController(id) && SendToController(id, text) != 0)
      ReportTextError(id, text.size(), 0);
  }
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
