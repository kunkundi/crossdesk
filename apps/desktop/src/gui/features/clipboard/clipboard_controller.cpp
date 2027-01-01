#include "features/clipboard/clipboard_controller.h"

#include <SDL3/SDL_clipboard.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_events.h>

#include <algorithm>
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
         session.connection_status_ == MiniRtcConnectionConnected;
}

bool CanQueueViewerText(const gui_detail::RemoteSession& session) {
  return !session.closing_ && session.control_mouse_ && !session.view_only_ &&
         (session.stream_window_open_ || session.clipboard_focused_ ||
          session.clipboard_target_ == gui_detail::RemoteSession::ClipboardTarget::Gallery);
}

#if defined(__linux__) && !defined(__OHOS__)
bool SDLCALL WatchClipboard(void* data, SDL_Event* event) {
  if (event->type == SDL_EVENT_CLIPBOARD_UPDATE && !event->clipboard.owner)
    static_cast<std::atomic<uint64_t>*>(data)->fetch_add(1);
  return true;
}
#endif

// Keep polling for missed SDL updates and pasteboard permission changes.
#if defined(__linux__) || defined(__OHOS__)
constexpr bool kPollClipboardContents = true;
#else
constexpr bool kPollClipboardContents = false;
#endif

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
  LocalVersion local;
  std::atomic<bool> ready{false};
};

ClipboardController::ClipboardController(GuiRuntime &owner) : owner_(owner) {}
ClipboardController::~ClipboardController() { Shutdown(); }

void ClipboardController::SetEventType(uint32_t event_type) {
  event_type_ = event_type;
}

uint32_t ClipboardController::event_type() const { return event_type_; }

void ClipboardController::SetInputCaptured(const std::shared_ptr<gui_detail::RemoteSession>& viewer) {
  if (auto deferred = deferred_file_session_.lock(); deferred && !deferred->IsFileClipboardTarget())
    deferred_file_session_.reset();
  std::lock_guard lock(pending_mutex_);
  if (viewer) {
    if (captured_file_session_.lock() == viewer) return;
    released_file_session_.reset();
    captured_file_session_ = viewer;
    file_sequence_on_capture_ = LocalChangeCount();
  } else if (file_sequence_on_capture_) {
    file_sequence_on_release_ = LocalChangeCount();
    file_sequence_on_capture_.reset();
    released_file_session_ = std::move(captured_file_session_);
    file_revision_on_release_ = clipboard_revision_.load();
    file_release_deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  }
}

uint64_t ClipboardController::LocalChangeCount() const {
#if defined(__linux__) && !defined(__OHOS__)
  if (const auto change = sdl_clipboard_changes_.load()) return change;
#endif
  return Clipboard::ChangeCount();
}

ClipboardController::LocalVersion ClipboardController::CurrentLocalVersion() const {
  return {LocalChangeCount(), clipboard_revision_.load()};
}

void ClipboardController::ResetLocalSamples(bool enabled) {
#ifdef _WIN32
  expired_reads_.clear();
#elif defined(__OHOS__)
  denied_change_.reset();
  manual_paste_ = {};
#endif
  sampled_change_.reset();
  paused_text_ = {};
  if (enabled) {
    PendingLocalUpdate();  // Ignore notifications queued before synchronization started.
    if (const auto change = LocalChangeCount()) paused_text_.change = change;
  }
  excluded_text_changes_.clear();
  next_poll_ = {};
  last_text_.clear();
  pending_text_devices_.clear();
  last_files_.clear();
  last_image_ = {};
  local_files_ = false;
  deferred_file_session_.reset();
}

void ClipboardController::Initialize(bool sync_enabled) {
#if defined(__linux__) && !defined(__OHOS__)
  // On native Wayland, count external changes at enqueue time, before the UI
  // drains or coalesces them. X11/XWayland use the server's selection events.
  if (!Clipboard::ChangeCount() && !sdl_clipboard_changes_.load() &&
      SDL_AddEventWatch(WatchClipboard, &sdl_clipboard_changes_))
    ++sdl_clipboard_changes_;
  if (Clipboard::UseWaylandClipboard()) {
    Clipboard::SetWaylandChangeCallback([this] {
      if (event_type_ != 0) {
        SDL_Event event{};
        event.type = event_type_;
        SDL_PushEvent(&event);
      }
    });
  }
#endif
  ResetLocalSamples(sync_enabled);
  sync_generation_.store(sync_enabled ? ++next_sync_generation_ : 0);
  events_enabled_.store(true, std::memory_order_release);
}

void ClipboardController::SetSyncEnabled(bool enabled) {
  if (enabled == SyncEnabled()) return;
  ResetLocalSamples(enabled);
  if (enabled) {
    sync_generation_.store(++next_sync_generation_);
    HandleLocalUpdate();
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
    remote_copy_notices_.clear();
    reads.swap(pending_reads_);
    pending_files_.reset();
#ifdef _WIN32
    released_file_session_.reset();
#endif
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
  const auto change = enabled ? LocalChangeCount() : 0;
  std::vector<std::string> revoke;
  {
    std::unique_lock lock(owner_.remote_sessions_mutex_);
    for (const auto& [id, session] : owner_.remote_sessions_) {
      if (session->device_preference_key_ != device) continue;
      if (enabled && !session->clipboard_sync_enabled_) {
        excluded_text_changes_[device] = change;
        if (!paused_text_.devices.empty() && CanQueueViewerText(*session))
          paused_text_.devices.try_emplace(device);
      }
      session->clipboard_sync_enabled_ = enabled;
      if (!enabled) {
        ++session->input_generation_;
        pending_text_devices_.erase(device);
        paused_text_.devices.erase(device);
        if (deferred_file_session_.lock() == session) deferred_file_session_.reset();
        revoke.push_back(id);
      }
    }
  }
  if (!enabled) {
    excluded_text_changes_.erase(device);
#ifdef _WIN32
    expired_reads_.erase(device);
#endif
    std::lock_guard lock(pending_mutex_);
    remote_copy_notices_.erase(device);
  }
  for (const auto& id : revoke) RevokeSessionFileOffers(id);
  if (enabled) HandleLocalUpdate();
}

void ClipboardController::Shutdown() {
  sync_generation_.store(0);
  events_enabled_.store(false, std::memory_order_release);
#if defined(__linux__) && !defined(__OHOS__)
  if (Clipboard::UseWaylandClipboard()) {
    Clipboard::SetWaylandChangeCallback(nullptr);
  }
  if (sdl_clipboard_changes_.load()) {
    SDL_RemoveEventWatch(WatchClipboard, &sdl_clipboard_changes_);
    sdl_clipboard_changes_.store(0);
  }
#endif
  StopFiles();
  ResetLocalSamples(false);
  {
    std::lock_guard lock(web_sessions_mutex_);
    web_sessions_.clear();
  }
  std::lock_guard<std::mutex> lock(pending_mutex_);
  remote_copy_notices_.clear();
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
  LocalVersion local;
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
      if (generation && generation == sync_generation_.load()) {
        if (!clip::Read32(data + 12)) session->local = CurrentLocalVersion();
        message = session->assembler.Receive(std::string_view(data, size));
        local = session->local;
      }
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
  if (kind == clip::kClear) {
    local = CurrentLocalVersion();
    message = clip::Frame(clip::kText, request);
  }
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
  if (!TryQueueRemoteText(generation, local, std::move(message), {}, complete, std::move(allowed)))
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
    const auto result = SendNativeText(remote_id, events.get(), text, [&](std::string_view packet) {
      return owner_.SendControllerData(remote_id, packet.data(), packet.size(),
                                       owner_.clipboard_label_.c_str());
    });
    return result == SendResult::Sent ? 0 : -1;
  }
  if (text.size() > web_clipboard::kMaxTextBytes) {
    ReportTextError(text.size(), web_clipboard::kMaxTextBytes);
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

void ClipboardController::ProtectUnsentText(const std::string& remote) {
  {
    std::lock_guard lock(web_sessions_mutex_);
    if (web_sessions_.contains(remote)) return;
  }
  const auto events = owner_.ControllerEvents(remote);
  if (!events) return;
  const auto id = events->ClipboardText().ProtectLocalCopy(remote, clipboard_revision_.load());
  if (!id) return;
  const auto packet = web_clipboard::Frame(web_clipboard::kCopyChanged, id);
  owner_.SendControllerData(remote, packet.data(), packet.size(), owner_.clipboard_label_.c_str());
}

void ClipboardController::ReceiveNativeText(const char* data, size_t size, const std::string& remote,
    PeerEventHandler& source, const std::shared_ptr<gui_detail::RemoteSession>& viewer) {
  const auto generation = sync_generation_.load();
  if (!data || (!viewer && !owner_.IsAuthorizedController(remote))) return;
  auto reply = [this, remote, handler = &source](uint32_t id, bool applied, bool replay = false) {
    if (!id || !owner_.IsAuthorizedController(remote)) return;
    auto events = owner_.ControllerEvents(remote);
    if (!events || events.get() != handler || !events->DataAllowed()) return;
    if (applied && !replay) {
      // Only the UI completion path records a write. Use the sequence from
      // the write itself, not one sampled after another app may have copied.
      events->ClipboardText().RecordApplied(
          remote, id, {sampled_change_.value_or(0), clipboard_revision_.load()});
    }
    const auto kind = applied ? web_clipboard::kApplied : web_clipboard::kRejected;
    const auto packet = web_clipboard::Frame(kind, id);
    if (owner_.SendControllerData(remote, packet.data(), packet.size(),
                                  owner_.clipboard_label_.c_str()) != 0)
      LOG_WARN("Failed to send clipboard write acknowledgment: request={}", id);
  };
  uint32_t notice = 0;
  if (size == web_clipboard::kHeaderBytes) {
    const auto kind = web_clipboard::Read32(data);
    if (kind == web_clipboard::kApplied || kind == web_clipboard::kRejected ||
        kind == web_clipboard::kCopyChanged || kind == web_clipboard::kWriteStatus) {
      const auto id = web_clipboard::Read32(data + 4);
      if (!id || web_clipboard::Read32(data + 8) || web_clipboard::Read32(data + 12)) return;
      if (kind == web_clipboard::kWriteStatus) {
        if (!viewer && generation &&
            source.ClipboardText().StillApplied(remote, id, CurrentLocalVersion()))
          reply(id, true, /*replay=*/true);
        return;
      }
      if (!viewer) {
        if (kind == web_clipboard::kApplied) source.ClipboardText().ConfirmLocalCopy(remote, id);
        return;
      }
      if (kind != web_clipboard::kCopyChanged) {
        source.ClipboardText().Acknowledge(remote, id, kind == web_clipboard::kApplied);
        return;
      }
      notice = id;
    }
  }
  if (viewer) {
    // The UI sets focus before draining this map. Check focus under the
    // same lock so it cannot flush an older copy between check and record.
    std::lock_guard lock(pending_mutex_);
    if (!generation || generation != sync_generation_.load() || !events_enabled_.load() ||
        !viewer->clipboard_sync_enabled_ || viewer->closing_ || viewer->view_only_) return;
    if (notice || !viewer->clipboard_focused_) {
      const auto& device = viewer->device_preference_key_;
      if (!device.empty() && (notice || ClipboardTextChannels::StartsText({data, size})))
        remote_copy_notices_[device] = {LocalChangeCount(), viewer, notice};
      return;
    }
  }
  if (!generation) {
    if (!viewer && size >= web_clipboard::kHeaderBytes && web_clipboard::Read32(data) == web_clipboard::kText &&
        web_clipboard::Read32(data + 12) == 0)
      reply(web_clipboard::Read32(data + 4), false);
    return;
  }
  const auto input = viewer ? viewer->input_generation_.load() : 0;
  const bool continuation = size >= web_clipboard::kHeaderBytes &&
      web_clipboard::Read32(data) == web_clipboard::kText && web_clipboard::Read32(data + 12);
  auto value = source.ClipboardText().Receive(remote, {data, size}, generation, input,
                                             continuation ? LocalVersion{} : CurrentLocalVersion());
  if (value.text.empty()) return;
  if (value.superseded) {
    if (!viewer && !value.connection.expired()) reply(value.request, false);
    return;
  }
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
  if (!TryQueueRemoteText(generation, value.local, std::move(value.text), viewer ? remote : std::string{},
                          complete, std::move(allowed)) && complete) complete(false);
}

bool ClipboardController::TryQueueRemoteText(uint64_t generation, LocalVersion local, std::string text,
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
    pending_write_ = PendingWrite{local, std::move(text), remote_id, session, input_generation,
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
#if defined(_WIN32) || defined(__APPLE__)
  while (!cached_pastes_.empty() && cached_pastes_.front().expires <= std::chrono::steady_clock::now())
    cached_pastes_.pop_front();
#endif
  if (!sync_generation_.load()) {
    return;
  }
  ApplyPendingWrite();
  ApplyPendingFiles();
  UpdateFilePaste();
  std::deque<std::function<void(std::optional<std::string>)>> reads;
  {
    std::lock_guard lock(pending_mutex_);
    reads.swap(pending_reads_);
  }
  if (!reads.empty()) {
#if defined(_WIN32) || defined(__OHOS__)
    const auto text = Clipboard::TryGetText();
#elif defined(__linux__)
    const auto text = [&]() -> std::optional<std::string> {
      if (Clipboard::UseWaylandClipboard()) {
        return Clipboard::TryGetWaylandText();
      }
      char* value = SDL_GetClipboardText();
      std::optional<std::string> result =
          value ? std::optional<std::string>{value} : std::nullopt;
      SDL_free(value);
      return result;
    }();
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
  const auto source = write->session.lock();
  if (!write->remote_id.empty()) {
    if (!source || source != owner_.FindRemoteSession(write->remote_id) || !source->CanSyncClipboard() ||
        source->input_generation_.load() != write->input_generation) {
      if (write->complete) write->complete(false);
      return;
    }
  }
  // The UI may have observed a copy after receipt even if the platform's
  // sequence was already advanced, or no native sequence is available.
  if ((write->allowed && !write->allowed()) ||
      write->local.revision != clipboard_revision_.load()) {
    if (write->complete) write->complete(false);
    return;
  }

#ifdef _WIN32
  if (std::chrono::steady_clock::now() >= write->expires_at) {
    LOG_WARN("Clipboard text write timed out: bytes={}", write->text.size());
    if (write->complete) write->complete(false);
    return;
  }
  // Compare under the clipboard lock on every attempt, including the first.
  uint64_t sequence = 0;
  const auto result = Clipboard::TrySetText(write->text, write->local.change, &sequence);
  const bool written = result == Clipboard::TextWriteResult::Written;
  if (written) {
    ClearFileOffer();
    RecordLocalText(std::move(write->text), sequence);
  } else if (result == Clipboard::TextWriteResult::Busy) {
    write->retry_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(16);
    std::lock_guard lock(pending_mutex_);
    if (!pending_write_) {
      write.swap(pending_write_);
      return;
    }
  } else if (result == Clipboard::TextWriteResult::Failed) {
    LOG_ERROR("Failed to write Windows clipboard text");
  }
#else
  const auto current_change = LocalChangeCount();
  const bool change_matches = write->local.change == current_change;
  const bool written = change_matches && SetLocalTextWithoutSync(std::move(write->text));
#if defined(__linux__) && !defined(__OHOS__)
  if (Clipboard::UseWaylandClipboard()) {
    LOG_DEBUG("Wayland clipboard apply remote text: written={} change_matches={} local_change={} current_change={}",
             written, change_matches, write->local.change, current_change);
  }
#endif
#endif
  if (written && source) pending_text_devices_ = TextViewerDevices(source->device_preference_key_);
  if (write->complete) write->complete(written);
}

bool ClipboardController::SetLocalTextWithoutSync(std::string text) {
  ClearFileOffer();
  uint64_t sequence = 0;
#ifdef _WIN32
  if (Clipboard::TrySetText(text, std::nullopt, &sequence) != Clipboard::TextWriteResult::Written)
    return false;
#else
#if defined(__linux__) && !defined(__OHOS__)
  if (Clipboard::UseWaylandClipboard()) {
    if (!Clipboard::TrySetWaylandText(text)) {
      LOG_ERROR("Failed to write Wayland clipboard text via wl-copy");
      return false;
    }
    sequence = LocalChangeCount();
  } else {
    if (!SDL_SetClipboardText(text.c_str())) {
      LOG_ERROR("Failed to write clipboard text: {}", SDL_GetError());
      return false;
    }
    // SDL may still have the XSetSelectionOwner request buffered. Flush its
    // connection before sampling the sequence on the independent X11 display.
    if (!sdl_clipboard_changes_.load()) SDL_PumpEvents();
    sequence = LocalChangeCount();
  }
#else
  if (!SDL_SetClipboardText(text.c_str())) {
    LOG_ERROR("Failed to write clipboard text: {}", SDL_GetError());
    return false;
  }
  sequence = LocalChangeCount();
#endif
#endif
  RecordLocalText(std::move(text), sequence);
  return true;
}

void ClipboardController::RecordLocalText(std::string text, uint64_t sequence) {
  // Suppress our write before SDL delivers its update. A later OS sequence
  // with the same bytes is a new copy.
  sampled_change_ = sequence;
  paused_text_ = {};
  excluded_text_changes_.clear();
  last_text_ = std::move(text);
  ++clipboard_revision_;
  last_files_.clear(); last_image_ = {}; local_files_ = false;
  deferred_file_session_.reset();
  SendLocalFiles(true);
  pending_text_devices_.clear();
}

bool ClipboardController::HasLocalRecipient() {
  {
    std::shared_lock lock(owner_.remote_sessions_mutex_);
    for (const auto& [_, session] : owner_.remote_sessions_) {
      if (!session || !session->clipboard_sync_enabled_ || !ConnectedViewer(*session)) continue;
      // A file offer can still be pasted after focus or control moves away.
      if (local_files_ || file_offer_ || session->clipboard_focused_) return true;
      if (session->IsFileClipboardTarget() && session->control_mouse_) return true;
    }
  }
  for (const auto& id : owner_.ConnectedControllers())
    if (owner_.IsAuthorizedController(id)) return true;
  return false;
}

void ClipboardController::ApplyRemoteCopyNotices() {
  decltype(remote_copy_notices_) copies;
  {
    std::lock_guard lock(pending_mutex_);
    if (remote_copy_notices_.empty()) return;
    copies.swap(remote_copy_notices_);
  }
  // A queued sample may predate even the local copy seen at receipt. Keep
  // only a distinct sample that is still current (copied after receipt).
  const auto sampled = sampled_change_ ? sampled_change_ : paused_text_.change;
  const auto current = LocalChangeCount();
  for (const auto& [device, copy] : copies) {
    const auto change = copy.change;
    const bool superseded = sampled == change || sampled != current;
    if (superseded) pending_text_devices_.erase(device);
    if (const auto viewer = copy.viewer.lock()) {
      std::shared_lock lock(owner_.remote_sessions_mutex_);
      // A late rejection for the old copy must not suppress future pastes.
      if (superseded && viewer->peer_events_)
        viewer->peer_events_->ClipboardText().SupersedeWrite(viewer->remote_id_);
      // Acknowledge in send order before publishing a newer local copy.
      if (copy.id && ConnectedViewer(*viewer) && viewer->clipboard_sync_enabled_ &&
          !viewer->view_only_) {
        const auto ack = web_clipboard::Frame(web_clipboard::kApplied, copy.id);
        MiniRtcSendReliableDataFrame(viewer->peer_, ack.data(), ack.size(),
                                     viewer->clipboard_label_.c_str());
      }
    }
#if defined(__linux__) && !defined(__OHOS__)
    // Without a native counter, the SDL token identifies only notifications.
    // If we already sampled this token, the queued value is gone. A different
    // value found by polling must still be deliverable after a missed event.
    if (sdl_clipboard_changes_.load() && sampled == change) continue;
#endif
    // Also cover a copy first sampled when focus returns.
    excluded_text_changes_[device] = change;
  }
}

void ClipboardController::HandleLocalUpdate(LocalUpdate update) {
  if (!sync_generation_.load()) return;
  read_interrupted_ = false;
#ifdef __OHOS__
  denied_change_.reset();
#endif
  ApplyRemoteCopyNotices();
  if (kPollClipboardContents && update == LocalUpdate::ExternalChange && !LocalChangeCount()) {
    excluded_text_changes_.clear();
    paused_text_.external_copy = true;
  }
  if (!HasLocalRecipient()) {
    if (sampled_change_ || update == LocalUpdate::ExternalChange) {
      auto devices = TextViewerDevices();
      if (!devices.empty()) paused_text_.devices = std::move(devices);
    }
    if (sampled_change_) {
      paused_text_.change = sampled_change_;
      paused_text_.had_sample = true;
      sampled_change_.reset();
      last_files_.clear();
      last_image_ = {};
      local_files_ = false;
      deferred_file_session_.reset();
      SendLocalFiles(true);
    }
    next_poll_ = {};
    return;
  }

  const auto now = std::chrono::steady_clock::now();
  if (update == LocalUpdate::Poll && now < next_poll_) return;
  const auto change = LocalChangeCount();
#ifdef _WIN32
  std::erase_if(expired_reads_, [change](const auto& item) { return item.second != change; });
#endif
  const bool poll_contents = !change || kPollClipboardContents;
#if defined(__linux__) && !defined(__OHOS__)
  const auto poll_interval = (poll_contents && !Clipboard::UseWaylandClipboard())
                                 ? std::chrono::seconds(2)
                                 : std::chrono::milliseconds(250);
#else
  const auto poll_interval = poll_contents ? std::chrono::seconds(2) : std::chrono::milliseconds(250);
#endif
  next_poll_ = now + poll_interval;
  if (!poll_contents && sampled_change_ == change) {
    paused_text_ = {};
    excluded_text_changes_.clear();
    if (local_files_) SendLocalFiles(false);
    else SendPendingViewerText();
    return;
  }
  const bool baseline = !sampled_change_;
#ifndef __OHOS__
  if (file_offer_) {
    if (Clipboard::OwnsFileOffer(file_offer_->offer)) {
      sampled_change_ = change;
      paused_text_ = {};
      excluded_text_changes_.clear();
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
  ClipboardImage image;
  // Do not materialize a pre-session image.
  // X11 can report an ownership change just before SDL learns the formats.
  const bool check_image = !change || (!baseline && (change != sampled_change_ ||
      (kPollClipboardContents && !last_image_ && update == LocalUpdate::ExternalChange)));
  // Text-only clients should never cause a native image to be read.
  const auto has_file_channel = [this] {
    std::lock_guard lock(file_sessions_mutex_);
    return !file_sessions_.empty();
  };
  if (check_image && has_file_channel()) {
    auto captured = Clipboard::GetImage(file_sequence, files);
    if (!captured || (kPollClipboardContents && change != LocalChangeCount())) {
      read_interrupted_ = true;
      next_poll_ = now + std::chrono::milliseconds(16);
      return;
    }
    image = std::move(*captured);
    // Keep the original files as a fallback until we have native pixels.
    if (image) files.clear();
  } else if (files.empty() && !check_image && last_image_ && !baseline) {
    // Linux polls even when its native change counter has not advanced.
    if (local_files_) SendLocalFiles(false);
    return;
  }
  if (!files.empty() || image) {
    oversized_text_bytes_ = 0;
    // Without an OS sequence the Linux backend samples PNG bytes at baseline.
    const bool changed = files != last_files_ || change != sampled_change_ ||
        bool(image) != bool(last_image_) ||
        (!change && (update == LocalUpdate::ExternalChange ||
                     (image.png && last_image_.png && *image.png != *last_image_.png)));
    sampled_change_ = file_sequence;
    paused_text_ = {};
    excluded_text_changes_.clear();
    if (changed) {
      if (!baseline) ++clipboard_revision_;
      last_image_ = std::move(image);
      last_files_ = std::move(files); last_text_.clear(); local_files_ = !baseline;
      pending_text_devices_.clear(); deferred_file_session_.reset();
    }
    if (!baseline) SendLocalFiles(changed, change);
    return;
  }
#endif
  if (!last_files_.empty() || last_image_) {
    ++clipboard_revision_;
    last_image_ = {};
    last_files_.clear(); local_files_ = false; deferred_file_session_.reset();
    SendLocalFiles(true);
  }
  std::string_view text;
#ifdef _WIN32
  // SDL returns an empty string when another process has the clipboard open.
  // Leave the sequence unsampled so the next poll can retry the same copy.
  const auto clipboard_text = Clipboard::TryGetText();
  if (!clipboard_text) {
    if (update != LocalUpdate::Poll) next_poll_ = now + std::chrono::milliseconds(16);
    return;
  }
  text = *clipboard_text;
#elif defined(__OHOS__)
  // ArkTS checks the type as part of the read. A separate SDL "has text"
  // check used to turn permission errors into successful empty samples.
  bool denied = false;
  const auto clipboard_text = Clipboard::TryGetText(&denied);
  if (!clipboard_text) {
    if (denied) {
      denied_change_ = change;
      pending_text_devices_.clear();
    } else {
      LOG_WARN("Failed to read local clipboard text: {}", SDL_GetError());
      read_interrupted_ = true;
    }
    return;
  }
  text = *clipboard_text;
#else
  std::optional<std::string> wayland_text;
  std::unique_ptr<char, decltype(&SDL_free)> clipboard_text(nullptr, SDL_free);
#if defined(__linux__) && !defined(__OHOS__)
  if (Clipboard::UseWaylandClipboard()) {
    wayland_text = Clipboard::TryGetWaylandText();
    if (wayland_text) {
      text = *wayland_text;
    }
  } else
#endif
  if (SDL_HasClipboardText()) {
    clipboard_text.reset(SDL_GetClipboardText());
    if (!clipboard_text) {
      LOG_WARN("Failed to read local clipboard text: {}", SDL_GetError());
      return;
    }
    text = clipboard_text.get();
  }
#endif
  // Clipboard reads can pump events. Never associate a newer value with an
  // earlier copy's exclusion. Preserve the pending state for the retry.
  if (kPollClipboardContents && change != LocalChangeCount()) {
    read_interrupted_ = true;
    next_poll_ = {};
    return;
  }
  const bool new_copy = change ? change != sampled_change_ : update == LocalUpdate::ExternalChange;
  auto paused = std::exchange(paused_text_, {});
  const bool copied_while_paused = baseline &&
      ((change && paused.change && *paused.change != change) || paused.external_copy ||
       (poll_contents && paused.had_sample && text != last_text_));
  const auto excluded = std::exchange(excluded_text_changes_, {});
  if (text.empty()) {
    oversized_text_bytes_ = 0;
    sampled_change_ = change;
    // A new image or other non-text format supersedes queued file offers too.
    if (!baseline && (new_copy || !last_text_.empty())) ++clipboard_revision_;
    last_text_.clear();
    pending_text_devices_.clear();
    return;
  }

  const size_t bytes = text.size();
  sampled_change_ = change;
  if (bytes > ClipboardTextChannels::kMaxTextBytes) {
    if (!baseline && (new_copy || bytes != oversized_text_bytes_)) {
      ++clipboard_revision_;
      for (const auto& id : owner_.ConnectedControllers())
        if (owner_.IsAuthorizedController(id)) ProtectUnsentText(id);
      ReportTextError(bytes, ClipboardTextChannels::kMaxTextBytes);
    }
    oversized_text_bytes_ = bytes;
    last_text_.clear();
    pending_text_devices_.clear();
    return;
  }
  oversized_text_bytes_ = 0;
  const bool repeated_copy = !baseline && new_copy &&
      (change || failed_text_revision_ == clipboard_revision_.load());
  if (text == last_text_ && !repeated_copy && !copied_while_paused) {
    SendPendingViewerText();
    return;
  }

  // Record the value before sending. Duplicate SDL notifications and a
  // remote write of the same value must not create a clipboard feedback loop.
  last_text_.assign(text);
  pending_text_devices_.clear();
  if (baseline && !copied_while_paused) return;
  ++clipboard_revision_;

  pending_text_devices_ = copied_while_paused && !paused.devices.empty()
      ? std::move(paused.devices) : TextViewerDevices();
  for (const auto& [device, sequence] : excluded) {
    if (sequence == change) pending_text_devices_.erase(device);
  }
#ifdef _WIN32
  for (const auto& [device, sequence] : expired_reads_) {
    if (sequence == change) pending_text_devices_.erase(device);
  }
#endif
  SendPendingViewerText();
  // Only outbound viewers receive a copy discovered on resume. A newly
  // connected controller must not receive text that predates its connection.
  if (baseline) return;
  for (const auto& id : owner_.ConnectedControllers()) {
    if (owner_.IsAuthorizedController(id)) {
      const int rc = SendToController(id, last_text_);
#if defined(__linux__) && !defined(__OHOS__)
      if (Clipboard::UseWaylandClipboard()) {
        LOG_DEBUG("Wayland clipboard send to controller {}: bytes={} rc={}", id, last_text_.size(), rc);
      }
#endif
      if (rc != 0) {
        ProtectUnsentText(id);
        ReportTextError(last_text_.size(), 0);
      }
    }
  }
}

ClipboardController::TextDevices ClipboardController::TextViewerDevices(
    const std::string& source_device) const {
  TextDevices devices;
  std::shared_lock lock(owner_.remote_sessions_mutex_);
  for (const auto& [_, session] : owner_.remote_sessions_) {
    if (!session || !session->clipboard_sync_enabled_ || !CanQueueViewerText(*session)) continue;
    const auto& device = session->device_preference_key_;
    if (!device.empty() && device != source_device) devices.try_emplace(device);
  }
  return devices;
}

void ClipboardController::SendPendingViewerText() {
  if (pending_text_devices_.empty()) return;
  std::shared_lock lock(owner_.remote_sessions_mutex_);
  for (const auto& [_, session] : owner_.remote_sessions_) {
    if (!session || !session->CanSyncClipboard() || !ConnectedViewer(*session) ||
        !session->control_mouse_ || session->view_only_) continue;
    const auto pending = pending_text_devices_.find(session->device_preference_key_);
    if (pending == pending_text_devices_.end() || pending->second.failed) continue;
    // Only retry a write the transport did not accept. Never resend text
    // because an ACK is late, or revive a failed copy on a later refocus.
    auto& retry = pending->second.retry_at;
    const auto now = std::chrono::steady_clock::now();
    if (now < retry) {
      next_poll_ = std::min(next_poll_, retry);
      continue;
    }
    const bool first = retry == std::chrono::steady_clock::time_point{};
    if (!first) {
      // The UI samples before applying incoming writes. Do not race a
      // newer host copy queued for this same tick.
      std::lock_guard pending_lock(pending_mutex_);
      if (pending_write_ && pending_write_->session.lock() == session) continue;
    }
    const bool expired = !first && now > retry + std::chrono::milliseconds(200);
    const auto result = expired ? SendResult::Failed : SendToViewer(*session, last_text_);
#if defined(__linux__) && !defined(__OHOS__)
    if (Clipboard::UseWaylandClipboard()) {
      LOG_DEBUG("Wayland clipboard send to viewer {}: bytes={} result={}",
               session->remote_id_, last_text_.size(), static_cast<int>(result));
    }
#endif
    if (result == SendResult::Sent) {
      pending_text_devices_.erase(pending);
    } else if (first && result == SendResult::Failed) {
      retry = now + std::chrono::milliseconds(40);
      next_poll_ = std::min(next_poll_, retry);
    } else {
      pending->second.failed = true;
      ReportTextError(last_text_.size(), 0);
    }
  }
}

ClipboardController::SendResult ClipboardController::SendNativeText(
    const std::string& remote, PeerEventHandler* events, const std::string& text,
    const std::function<int(std::string_view)>& send, uint32_t request) {
  if (!events) return SendResult::Failed;
  const auto result = events->ClipboardText().Send(remote, text,
      [&](std::string_view packet) { return send(packet) == 0; }, request);
  if (result == SendResult::PeerLimit) ReportTextError(text.size(), kMaxClipboardBytes);
  if (result == SendResult::TooLarge) ReportTextError(text.size(), ClipboardTextChannels::kMaxTextBytes);
  return result;
}

ClipboardController::SendResult ClipboardController::SendToViewer(
    const gui_detail::RemoteSession& viewer, const std::string& text) {
  auto events = viewer.peer_events_;
  if (!events) return SendResult::Failed;
  auto receipt = events->ClipboardText().StartWrite(viewer.remote_id_, clipboard_revision_.load());
  const auto result = SendNativeText(viewer.remote_id_, events.get(), text,
      [&](std::string_view packet) {
        return MiniRtcSendReliableDataFrame(viewer.peer_, packet.data(), packet.size(),
                                            viewer.clipboard_label_.c_str());
      }, receipt ? receipt->id : 0);
  if (result != SendResult::Sent && receipt)
    receipt->state = ClipboardTextChannels::WriteState::Rejected;
  return result;
}

#ifdef __OHOS__
bool ClipboardController::SendManualPaste(
    const std::shared_ptr<gui_detail::RemoteSession>& viewer, uint64_t change) {
  const auto eligible = [&] {
    const auto it = owner_.remote_sessions_.find(viewer->remote_id_);
    return it != owner_.remote_sessions_.end() && it->second == viewer && ConnectedViewer(*viewer) &&
           viewer->CanSyncClipboard() && viewer->control_mouse_ && !viewer->view_only_;
  };
  std::shared_lock lock(owner_.remote_sessions_mutex_);
  if (!eligible()) return false;
  // A newer remote copy takes precedence over an older local one.
  const auto excluded = excluded_text_changes_.find(viewer->device_preference_key_);
  if (excluded != excluded_text_changes_.end() && excluded->second == change) return true;
  if (change && sampled_change_ == change && !last_text_.empty()) return true;
  const auto input = viewer->input_generation_.load();
  lock.unlock();
  const auto text = Clipboard::ReadPasteText();
  if (!text || change != LocalChangeCount()) return false;

  // A gesture grants access for this paste only. Do not store its text in
  // last_text_ or enqueue it for other viewers or connected controllers.
  lock.lock();
  if (!eligible() || viewer->input_generation_.load() != input) return false;
  if (text->empty()) return true;
  // Restoring automatic access must not broadcast this paste to other peers.
  sampled_change_.reset();
  paused_text_ = {};
  if (change) paused_text_.change = change;
  last_text_.clear();
  manual_paste_ = {++clipboard_revision_, change, text->size()};
  return SendToViewer(*viewer, *text) == SendResult::Sent;
}
#endif

ClipboardController::PasteSample ClipboardController::PreparePaste(PasteStep step) {
  const auto generation = sync_generation_.load();
  const auto session = owner_.FindRemoteSession(owner_.controlled_remote_id_);
  if (!generation || !session || !session->CanSyncClipboard()) return {};
  const bool sample_local = step != PasteStep::AwaitWrite;
  if (sample_local) {
    HandleLocalUpdate(PendingLocalUpdate());
    if (read_interrupted_) return {{}, true, generation};
#ifdef __OHOS__
    if (step == PasteStep::CtrlV && denied_change_ && !SendManualPaste(session, *denied_change_)) {
      ReportPasteFailure("Harmony clipboard paste failed");
      return {.generation = generation, .send_failed = true};
    }
#endif
  } else {
    ApplyRemoteCopyNotices();
  }
  const auto revision = clipboard_revision_.load();
#ifdef _WIN32
  // The OS sequence identifies the copy even while another application has
  // the clipboard open and we cannot sample its text yet.
  const auto sequence = Clipboard::ChangeCount();
  const auto expired = expired_reads_.find(session->device_preference_key_);
  if (expired != expired_reads_.end() && expired->second == sequence)
    return {.generation = generation, .copy_sequence = sequence, .send_failed = true};
  if (sampled_change_ != sequence) return {{}, true, generation, sequence};
#else
  const auto sequence = revision;
#endif
  if (local_files_ && last_image_) {
    auto receipt = ImageReceiptFor(session);
    if (receipt && receipt->revision == revision) {
      if (sample_local) receipt->paste_requested = true;
      return {.receipt = std::move(receipt), .generation = generation, .copy_sequence = sequence,
              .image = true};
    }
    return {};
  }
  if (local_files_ && !last_files_.empty())
    return {.generation = generation, .copy_sequence = sequence, .files = true};
  const auto pending = pending_text_devices_.find(session->device_preference_key_);
  if (pending != pending_text_devices_.end()) {
    return {.reading = !pending->second.failed, .generation = generation, .copy_sequence = sequence,
            .bytes = last_text_.size(), .send_failed = pending->second.failed};
  }
  const auto events = session->peer_events_;
  auto bytes = last_text_.size();
#ifdef __OHOS__
  if (manual_paste_.bytes && manual_paste_.revision == revision) {
    if (!sample_local && manual_paste_.change != LocalChangeCount())
      return {.generation = generation, .send_failed = true};
    bytes = manual_paste_.bytes;
  }
#endif
  auto receipt = events && bytes
      ? events->ClipboardText().LastWrite(session->remote_id_, revision) : nullptr;
  if (receipt && receipt->state == ClipboardTextChannels::WriteState::Pending &&
      std::chrono::steady_clock::now() >= receipt->query_at) {
    receipt->query_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
    const auto query = web_clipboard::Frame(web_clipboard::kWriteStatus, receipt->id);
    std::shared_lock lock(owner_.remote_sessions_mutex_);
    if (ConnectedViewer(*session) && session->peer_events_ == events &&
        session->CanSyncClipboard() && !session->view_only_)
      MiniRtcSendReliableDataFrame(session->peer_, query.data(), query.size(),
                                   session->clipboard_label_.c_str());
  }
  return {std::move(receipt), false, generation, sequence, bytes};
}

void ClipboardController::ReportPasteFailure(const char* reason,
                                             [[maybe_unused]] uint64_t unread_sequence) {
#ifdef _WIN32
  if (unread_sequence && sampled_change_ != unread_sequence) {
    if (auto session = owner_.FindRemoteSession(owner_.controlled_remote_id_))
      expired_reads_[session->device_preference_key_] = unread_sequence;
  }
#endif
  LOG_WARN("Clipboard paste cancelled: reason={}", reason);
  if (!last_image_) ReportTextError(last_text_.size(), 0);
}

void ClipboardController::ReportTextError(size_t bytes, size_t limit) {
  const auto revision = clipboard_revision_.load();
  if (failed_text_revision_ == revision) return;
  failed_text_revision_ = revision;
  LOG_WARN("Clipboard text not sent: bytes={}, limit={}", bytes, limit);
}

std::optional<ClipboardController::Notification> ClipboardController::NotificationSnapshot() {
  std::lock_guard lock(file_progress_mutex_);
  return file_progress_;
}

void ClipboardController::DismissNotification(uint64_t id) {
  std::lock_guard lock(file_progress_mutex_);
  if (!file_progress_ || file_progress_->id != id) return;
  dismissed_file_progress_id_ = id;
  file_progress_.reset(); file_progress_session_.reset();
}

} // namespace crossdesk
