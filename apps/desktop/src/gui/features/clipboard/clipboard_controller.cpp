#include "features/clipboard/clipboard_controller.h"

#include <SDL3/SDL_clipboard.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_events.h>

#include <cstring>
#include <shared_mutex>
#include <string_view>
#include <utility>
#include <vector>

#include "rd_log.h"
#include "runtime/gui_runtime.h"
#include "web_clipboard_protocol.h"
#include "clipboard.h"

namespace crossdesk {
namespace {

// Keep a reliable clipboard message within MiniRTC/KCP's single-message
// fragmentation window (MTU is configured to 1200 bytes).
constexpr size_t kMaxClipboardTextBytes = 128 * 1024;

bool ConnectedViewer(const gui_detail::RemoteSession& session) {
  return !session.closing_ && session.peer_ &&
         session.connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected;
}

// FNV-1a keeps the feedback-loop baseline stable for a PNG byte sequence.
uint64_t HashClipboardImage(std::string_view bytes) {
  uint64_t hash = 1469598103934665603ull;
  for (const char raw : bytes) {
    hash ^= static_cast<unsigned char>(raw);
    hash *= 1099511628211ull;
  }
  return hash;
}

} // namespace

struct ClipboardController::WebSession {
  std::weak_ptr<PeerEventHandler> events;
  web_clipboard::Assembler assembler;
  web_clipboard::ImageAssembler image_assembler;
  std::atomic<bool> ready{false};
  std::atomic<bool> image_supported{false};
};

ClipboardController::ClipboardController(GuiRuntime &owner) : owner_(owner) {}
ClipboardController::~ClipboardController() { Shutdown(); }

void ClipboardController::SetEventType(uint32_t event_type) {
  event_type_ = event_type;
}

uint32_t ClipboardController::event_type() const { return event_type_; }

void ClipboardController::Initialize() {
  sampled_change_.reset();
  next_poll_ = {};
  last_text_.clear();
  last_image_hash_ = 0;
  deferred_local_session_.reset();
  last_files_.clear();
  local_files_ = false;
  deferred_file_session_.reset();

  events_enabled_.store(true, std::memory_order_release);
}

void ClipboardController::Shutdown() {
  events_enabled_.store(false, std::memory_order_release);
  StopFiles();
  deferred_local_session_.reset();
  {
    std::lock_guard lock(web_sessions_mutex_);
    web_sessions_.clear();
  }
  std::lock_guard<std::mutex> lock(pending_mutex_);
  pending_remote_text_.reset();
  pending_remote_image_.reset();
  pending_image_complete_ = {};
  pending_image_allowed_ = {};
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
    if (!hello && kind == clip::kCapabilities) {
      if (!session->ready.load(std::memory_order_acquire) ||
          size != clip::kHeaderBytes + 4) return;
      const uint32_t capabilities = clip::Read32(data + clip::kHeaderBytes);
      session->image_supported.store(
          (capabilities & clip::kCapabilityImage) != 0,
          std::memory_order_release);
      return;
    }
    if (!hello && kind == clip::kImage) {
      if (!session->ready.load(std::memory_order_acquire)) return;
      message = session->image_assembler.Receive(std::string_view(data, size));
    } else if (!hello && kind != clip::kRead && kind != clip::kClear) {
      if (!session->ready.load(std::memory_order_acquire) ||
          kind != clip::kText || !request) return;
      message = session->assembler.Receive(std::string_view(data, size));
    }
  }
  if (hello) {
    if (!WebSessionActive(remote_id, session)) return;
    const auto ready = clip::Frame(clip::kReady, 0, clip::kVersion);
    if (owner_.SendControllerData(remote_id, ready.data(), ready.size(),
                                  clip::kStream) == 0) {
      session->ready.store(true, std::memory_order_release);
      // Advertise image support after READY. Older peers ignore the unknown
      // kind and keep using text and file clipboard.
      const auto capabilities = clip::CapabilitiesFrame(clip::kCapabilityImage);
      owner_.SendControllerData(remote_id, capabilities.data(),
                                capabilities.size(), clip::kStream);
    }
    return;
  }
  if ((kind == clip::kRead || kind == clip::kClear) &&
      (!session->ready.load(std::memory_order_acquire) || !request ||
       size != clip::kHeaderBytes)) return;
  if (kind == clip::kRead) {
    const auto send = [this, remote_id, session](const std::string& frame) {
      return WebSessionActive(remote_id, session) &&
          owner_.SendControllerData(remote_id, frame.data(), frame.size(), clip::kStream) == 0;
    };
    if (!QueueRead([send, request](std::optional<std::string> text) {
      if (!text) send(clip::Frame(clip::kRejected, request));
      else if (text->empty()) send(clip::Frame(clip::kEmpty, request));
      else if (!clip::SendText(*text, request, 16 * 1024, send))
        send(clip::Frame(clip::kRejected, request));
    })) send(clip::Frame(clip::kRejected, request));
    return;
  }
  if (kind == clip::kImage) {
    if (message.empty()) return;
    const std::weak_ptr<WebSession> weak = session;
    auto allowed = [this, remote_id, weak] {
      return WebSessionActive(remote_id, weak.lock());
    };
    auto complete = [this, remote_id, request, allowed](bool applied) {
      if (!allowed() || !request) return;
      const auto ack =
          clip::Frame(applied ? clip::kApplied : clip::kRejected, request);
      owner_.SendControllerData(remote_id, ack.data(), ack.size(),
                                clip::kStream);
    };
    QueueRemoteImage(message.data() + clip::kHeaderBytes,
                     message.size() - clip::kHeaderBytes, {},
                     std::move(complete), std::move(allowed));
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
  QueueRemoteText(message.data() + clip::kHeaderBytes,
                 message.size() - clip::kHeaderBytes, {},
                 std::move(complete), std::move(allowed));
}

int ClipboardController::SendToController(const std::string& remote_id,
                                          const std::string& text) {
  std::shared_ptr<WebSession> session;
  {
    std::lock_guard lock(web_sessions_mutex_);
    const auto found = web_sessions_.find(remote_id);
    if (found != web_sessions_.end()) session = found->second;
  }
  if (!session) return owner_.SendControllerData(
      remote_id, text.data(), text.size(), owner_.clipboard_label_.c_str());
  if (!session->ready.load(std::memory_order_acquire)) return 0;
  // Framing belongs to CrossDesk. Keep each complete packet within 16 KiB.
  return web_clipboard::SendText(text, 0, 16 * 1024,
      [this, &remote_id, &session](const std::string& frame) {
        return WebSessionActive(remote_id, session) &&
               owner_.SendControllerData(remote_id, frame.data(), frame.size(),
                                        web_clipboard::kStream) == 0;
      }) ? 0 : -1;
}

int ClipboardController::SendImageToController(const std::string& remote_id,
                                               const std::string& png) {
  std::shared_ptr<WebSession> session;
  {
    std::lock_guard lock(web_sessions_mutex_);
    const auto found = web_sessions_.find(remote_id);
    if (found != web_sessions_.end()) session = found->second;
  }
  if (!session || !session->ready.load(std::memory_order_acquire) ||
      !session->image_supported.load(std::memory_order_acquire))
    return 0;  // Peer keeps text/file clipboard; image is simply skipped.
  return web_clipboard::SendImage(
      png, 0, 16 * 1024,
      [this, &remote_id, &session](const std::string& frame) {
        return WebSessionActive(remote_id, session) &&
               owner_.SendControllerData(remote_id, frame.data(), frame.size(),
                                        web_clipboard::kStream) == 0;
      }) ? 0 : -1;
}

void ClipboardController::QueueRemoteText(const char* data, size_t size,
                                          const std::string& remote_id,
                                          std::function<void(bool)> complete,
                                          std::function<bool()> allowed) {
  if (!events_enabled_.load(std::memory_order_acquire)) {
    return;
  }
  if (!data || (size == 0 && !complete)) {
    return;
  }
  if (size > kMaxClipboardTextBytes) {
    LOG_WARN("Ignore oversized remote clipboard text: {} bytes", size);
    return;
  }
  if (std::memchr(data, '\0', size) != nullptr) {
    LOG_WARN("Ignore remote clipboard text containing an embedded NUL byte");
    return;
  }

  const auto session =
      remote_id.empty() ? nullptr : owner_.FindRemoteSession(remote_id);
  if (!remote_id.empty() && (!session || !session->clipboard_allowed_.load()))
    return;
  const auto generation = session ? session->input_generation_.load() : 0;
  std::function<void(bool)> superseded;
  std::function<void(bool)> superseded_image;
  {
    std::lock_guard<std::mutex> lock(pending_mutex_);
    if (!events_enabled_.load(std::memory_order_relaxed)) {
      return;
    }
    // Only the newest clipboard value matters. Replacing it also bounds the
    // amount of memory a busy or malicious peer can queue.
    pending_remote_text_ = std::string(data, size);
    pending_remote_id_ = remote_id;
    pending_session_ = session;
    pending_generation_ = generation;
    superseded = std::move(pending_complete_);
    pending_complete_ = std::move(complete);
    pending_allowed_ = std::move(allowed);
    superseded_image = std::move(pending_image_complete_);
    pending_remote_image_.reset();
    pending_image_complete_ = {};
    pending_image_allowed_ = {};
  }
  if (superseded) superseded(false);
  if (superseded_image) superseded_image(false);

  SDL_Event event{};
  event.type = event_type_;
  if (event_type_ != 0 && !SDL_PushEvent(&event)) {
    // MainLoop also drains the pending value after its wait timeout.
    LOG_WARN("Failed to wake SDL loop for remote clipboard text: {}",
             SDL_GetError());
  }
}

void ClipboardController::QueueRemoteImage(
    const char* data, size_t size, const std::string& remote_id,
    std::function<void(bool)> complete, std::function<bool()> allowed) {
  if (!events_enabled_.load(std::memory_order_acquire)) return;
  if (!data || size == 0) return;
  if (size > web_clipboard::kMaxImageBytes) {
    LOG_WARN("Ignore oversized remote clipboard image: {} bytes", size);
    return;
  }
  const auto session =
      remote_id.empty() ? nullptr : owner_.FindRemoteSession(remote_id);
  if (!remote_id.empty() && (!session || !session->clipboard_allowed_.load()))
    return;
  const auto generation = session ? session->input_generation_.load() : 0;
  std::function<void(bool)> superseded;
  {
    std::lock_guard<std::mutex> lock(pending_mutex_);
    if (!events_enabled_.load(std::memory_order_relaxed)) return;
    // An image and a text value cannot be pasted at the same time; the newest
    // value wins and the superseded completion is reported as rejected.
    std::function<void(bool)> superseded_text;
    superseded_text = std::move(pending_complete_);
    pending_remote_text_.reset();
    pending_complete_ = {};
    pending_allowed_ = {};
    pending_remote_image_ = std::string(data, size);
    pending_image_id_ = remote_id;
    pending_image_session_ = session;
    pending_image_generation_ = generation;
    superseded = std::move(pending_image_complete_);
    pending_image_complete_ = std::move(complete);
    pending_image_allowed_ = std::move(allowed);
    if (superseded_text) superseded_text(false);
  }
  if (superseded) superseded(false);

  SDL_Event event{};
  event.type = event_type_;
  if (event_type_ != 0 && !SDL_PushEvent(&event)) {
    LOG_WARN("Failed to wake SDL loop for remote clipboard image: {}",
             SDL_GetError());
  }
}

bool ClipboardController::QueueRead(std::function<void(std::optional<std::string>)> complete) {
  {
    std::lock_guard lock(pending_mutex_);
    if (!events_enabled_.load() || pending_reads_.size() >= 32) return false;
    pending_reads_.push_back(std::move(complete));
  }
  SDL_Event event{};
  event.type = event_type_;
  if (event_type_) SDL_PushEvent(&event);
  return true;
}

void ClipboardController::ApplyPendingRemoteText() {
  if (!events_enabled_.load(std::memory_order_acquire)) {
    return;
  }
  ApplyPendingWrite();
  ApplyPendingImage();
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
  if (!source_id.empty()) {
    auto props = owner_.FindRemoteSession(source_id);
    if (!props || props != source_session.lock() ||
        !props->clipboard_allowed_.load() ||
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
  // the last poll, even when the received text still matches last_text_.
  const bool written = SetLocalTextWithoutSync(std::move(*pending_text));
  if (complete) complete(written);
}

bool ClipboardController::SetLocalTextWithoutSync(std::string text) {
  ClearFileOffer();
  if (!SDL_SetClipboardText(text.c_str())) {
    LOG_ERROR("Failed to write clipboard text: {}", SDL_GetError());
    return false;
  }

  // Record the write before SDL delivers its clipboard update event.
  last_text_ = std::move(text);
  ++clipboard_revision_;
  last_files_.clear(); local_files_ = false;
  deferred_file_session_.reset();
  SendLocalFiles(true);
  deferred_local_session_.reset();
  return true;
}

void ClipboardController::ApplyPendingImage() {
  std::optional<std::string> pending_image;
  std::string source_id;
  std::weak_ptr<gui_detail::RemoteSession> source_session;
  uint64_t generation = 0;
  std::function<void(bool)> complete;
  std::function<bool()> allowed;
  {
    std::lock_guard<std::mutex> lock(pending_mutex_);
    pending_image.swap(pending_remote_image_);
    source_id.swap(pending_image_id_);
    source_session.swap(pending_image_session_);
    generation = pending_image_generation_;
    complete.swap(pending_image_complete_);
    allowed.swap(pending_image_allowed_);
  }
  if (!pending_image) return;
  if (!source_id.empty()) {
    auto props = owner_.FindRemoteSession(source_id);
    if (!props || props != source_session.lock() ||
        !props->clipboard_allowed_.load() ||
        props->input_generation_.load() != generation) {
      if (complete) complete(false);
      return;
    }
  }
  if (allowed && !allowed()) {
    if (complete) complete(false);
    return;
  }
  if (!Clipboard::SetImage(*pending_image)) {
    LOG_WARN("Failed to set remote clipboard image");
    if (complete) complete(false);
    return;
  }
  // Record the baseline before the clipboard notification arrives so the
  // image is not sent back to the peer that just wrote it.
  last_image_hash_ = HashClipboardImage(*pending_image);
  last_text_.clear();
  last_files_.clear();
  local_files_ = false;
  deferred_file_session_.reset();
  deferred_local_session_.reset();
  ++clipboard_revision_;
  if (complete) complete(true);
}

bool ClipboardController::HasLocalRecipient() {
  {
    std::shared_lock lock(owner_.remote_sessions_mutex_);
    for (const auto& [_, session] : owner_.remote_sessions_) {
      if (!session || !ConnectedViewer(*session)) continue;
      // A file offer can still be pasted after focus or control moves away.
      if (local_files_ || file_offer_ || session->clipboard_allowed_) return true;
      if (session->stream_window_open_ && session->last_focused_stream_ &&
          session->control_mouse_) return true;
    }
  }
  for (const auto& id : owner_.ConnectedControllers())
    if (owner_.IsAuthorizedController(id)) return true;
  return false;
}

void ClipboardController::HandleLocalUpdate(LocalUpdate update) {
  if (!events_enabled_.load(std::memory_order_acquire)) return;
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
  auto snapshot = Clipboard::GetFiles();
  if (!snapshot) return;
  auto files = std::move(*snapshot);
  if (!files.empty()) {
    const bool changed = files != last_files_ || change != sampled_change_ ||
        (change == 0 && update == LocalUpdate::ExternalChange);
    sampled_change_ = change;
    if (changed) {
      if (!baseline) ++clipboard_revision_;
      last_files_ = std::move(files); last_text_.clear(); local_files_ = !baseline;
      deferred_local_session_.reset(); deferred_file_session_.reset();
    }
    if (!baseline) SendLocalFiles(changed);
    return;
  }
#endif
  if (!last_files_.empty()) {
    ++clipboard_revision_;
    last_files_.clear(); local_files_ = false; deferred_file_session_.reset();
    SendLocalFiles(true);
  }
  // Image clipboard takes precedence over text once files are absent.
  if (Clipboard::HasImage()) {
    std::string png;
    if (Clipboard::GetImage(&png) &&
        png.size() <= web_clipboard::kMaxImageBytes) {
      sampled_change_ = change;
      const uint64_t hash = HashClipboardImage(png);
      if (hash != last_image_hash_) {
        last_image_hash_ = hash;
        if (!baseline) ++clipboard_revision_;
        last_text_.clear();
        last_files_.clear();
        local_files_ = false;
        deferred_local_session_.reset();
        deferred_file_session_.reset();
        if (!baseline) SendImageToPeers(png);
      }
      return;
    }
  }
  if (last_image_hash_) {
    last_image_hash_ = 0;
    ++clipboard_revision_;
  }
  if (!SDL_HasClipboardText()) {
    sampled_change_ = change;
    if (!last_text_.empty()) ++clipboard_revision_;
    last_text_.clear();
    deferred_local_session_.reset();
    return;
  }

  char *clipboard_text = SDL_GetClipboardText();
  if (!clipboard_text) {
    LOG_WARN("Failed to read local clipboard text: {}", SDL_GetError());
    return;
  }

  std::string text(clipboard_text);
  SDL_free(clipboard_text);
  sampled_change_ = change;
  if (text == last_text_) {
    SendDeferredLocalText();
    return;
  }

  // Record the value before sending. Duplicate SDL notifications and a
  // remote write of the same value must not create a clipboard feedback loop.
  last_text_ = std::move(text);
  deferred_local_session_.reset();
  if (baseline) return;
  ++clipboard_revision_;
  if (last_text_.empty()) return;
  if (last_text_.size() > kMaxClipboardTextBytes) {
    LOG_WARN("Ignore oversized local clipboard text: {} bytes", last_text_.size());
    return;
  }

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
      !ConnectedViewer(*session) ||
      !session->stream_window_open_ || !session->last_focused_stream_ ||
      !session->control_mouse_) {
    deferred_local_session_.reset();
    return;
  }
  if (!session->clipboard_allowed_.load()) {
    return;
  }

  const int ret = MiniRtcSendReliableDataFrame(
      session->peer_, last_text_.data(), last_text_.size(),
      session->clipboard_label_.c_str());
  if (ret != 0) {
    LOG_WARN("Failed to send deferred clipboard data, ret={}", ret);
    return;
  }
  deferred_local_session_.reset();
}

int ClipboardController::SendToPeers(const std::string &text) {
  std::shared_lock lock(owner_.remote_sessions_mutex_);
  for (const auto &[remote_id, props] : owner_.remote_sessions_) {
    if (!props || !ConnectedViewer(*props)) {
      continue;
    }
    if (!props->clipboard_allowed_.load()) {
      // Copying in another local app temporarily releases keyboard control.
      // Keep this copy for the same selected stream, without sharing it with
      // background windows or DeskHub previews.
      if (props->stream_window_open_ && props->last_focused_stream_ && props->control_mouse_) {
        deferred_local_session_ = props;
      }
      continue;
    }

    const int ret =
        MiniRtcSendReliableDataFrame(props->peer_, text.data(), text.size(),
                              props->clipboard_label_.c_str());
    if (ret != 0) {
      LOG_WARN("Failed to send clipboard data, ret={}", ret);
      return ret;
    }
  }

  lock.unlock();
  for (const auto& id : owner_.ConnectedControllers()) {
    const int ret = SendToController(id, text);
    if (ret != 0) return ret;
  }

  return 0;
}

int ClipboardController::SendImageToPeers(const std::string& png) {
  std::vector<std::string> remote_ids;
  {
    std::shared_lock lock(owner_.remote_sessions_mutex_);
    for (const auto& [remote_id, props] : owner_.remote_sessions_) {
      if (!props || !ConnectedViewer(*props)) continue;
      if (!props->clipboard_allowed_.load()) continue;
      remote_ids.push_back(remote_id);
    }
  }
  for (const auto& remote_id : remote_ids) {
    const int ret = SendImageToController(remote_id, png);
    if (ret != 0) return ret;
  }
  for (const auto& id : owner_.ConnectedControllers()) {
    const int ret = SendImageToController(id, png);
    if (ret != 0) return ret;
  }
  return 0;
}

} // namespace crossdesk
