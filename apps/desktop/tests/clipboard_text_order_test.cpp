// Drive the real controller with a fake OS clipboard and two native peers.
#include <SDL3/SDL_clipboard.h>
#include <SDL3/SDL_events.h>
#if defined(__linux__) && !defined(__OHOS__)
#include <SDL3/SDL_init.h>
#endif

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <shared_mutex>
#include <thread>

#include "features/clipboard/clipboard_controller.h"

namespace crossdesk {

void Expect(bool ok, const char* message) {
  if (!ok) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

const auto ui_thread = std::this_thread::get_id();
std::atomic<uint64_t> sequence{1};
std::string local = "initial";
void CheckUI() {
  Expect(std::this_thread::get_id() == ui_thread, "clipboard content accessed on transport thread");
}
#if defined(__linux__) && !defined(__OHOS__)
uint64_t Clipboard::ChangeCount() { return 0; }
#else
uint64_t Clipboard::ChangeCount() { return sequence.load(); }
#endif

// The system observes a copy before the UI drains its notification.
void Copied(bool owner = false) {
  ++sequence;
#if defined(__linux__) && !defined(__OHOS__)
  SDL_Event event{};
  event.type = SDL_EVENT_CLIPBOARD_UPDATE;
  event.clipboard.owner = owner;
  Expect(SDL_PushEvent(&event), "could not queue clipboard notification");
#else
  (void)owner;
#endif
}

bool Clipboard::OwnsFileOffer(const std::shared_ptr<ClipboardFilePromise>&) { return false; }
#ifdef _WIN32
std::optional<std::string> Clipboard::TryGetText() { CheckUI(); return local; }
Clipboard::TextWriteResult Clipboard::TrySetText(
    const std::string& text, std::optional<uint64_t>, uint64_t* change) {
  CheckUI();
  local = text;
  *change = ++sequence;
  return TextWriteResult::Written;
}
std::optional<std::vector<std::string>> Clipboard::GetFiles(uint64_t*) { CheckUI(); return {{}}; }
#else
std::optional<std::vector<std::string>> Clipboard::GetFiles() { CheckUI(); return {{}}; }
bool copy_during_read = false;
bool SDL_HasClipboardText() {
  CheckUI();
  if (copy_during_read) {
    copy_during_read = false;
    local = "copy during read";
    Copied();
  }
  return !local.empty();
}
#ifdef __OHOS__
char* SDL_GetClipboardText() { CheckUI(); return strdup(local.c_str()); }
#else
char* SDL_GetClipboardText() { CheckUI(); return local.data(); }
void SDL_free(void*) {}
#endif
bool SDL_SetClipboardText(const char* text) {
  CheckUI();
  local = text;
  Copied(true);
  return true;
}
#endif

class PeerEventHandler {
 public:
  bool DataAllowed() const { return true; }
  ClipboardTextChannels& ClipboardText() { return channels; }
  ClipboardTextChannels channels;
};

enum MiniRtcConnectionStatus { MiniRtcConnectionConnected };
struct gui_detail::RemoteSession {
  std::string remote_id_, device_preference_key_, clipboard_label_ = kClipboardStream;
  std::atomic<bool> clipboard_focused_{false}, clipboard_sync_enabled_{true};
  std::atomic<uint64_t> input_generation_{0};
  bool CanSyncClipboard() const { return clipboard_sync_enabled_ && clipboard_focused_; }
  bool closing_ = false, control_mouse_ = true, view_only_ = false;
  bool stream_window_open_ = true, last_focused_stream_ = false;
  MiniRtcConnectionStatus connection_status_ = MiniRtcConnectionConnected;
  std::shared_ptr<PeerEventHandler> peer_events_ = std::make_shared<PeerEventHandler>();
  std::vector<std::string> sent;
  RemoteSession* peer_ = this;
};

using Session = gui_detail::RemoteSession;
int MiniRtcSendReliableDataFrame(Session* peer, const char* data, size_t size, const char*) {
  peer->sent.emplace_back(data, size);
  return 0;
}

class GuiRuntime {
 public:
  std::string controlled_remote_id_, clipboard_label_ = kClipboardStream;
  std::shared_mutex remote_sessions_mutex_;
  std::unordered_map<std::string, std::shared_ptr<Session>> remote_sessions_;
  bool unattended_host_ = false;
  std::shared_ptr<Session> FindRemoteSession(const std::string& id) {
    return remote_sessions_.at(id);
  }
  std::vector<std::string> ConnectedControllers() { return {}; }
  bool IsAuthorizedController(const std::string&) { return false; }
  std::shared_ptr<PeerEventHandler> ControllerEvents(const std::string&) { return {}; }
  int SendControllerData(const std::string&, const char*, size_t, const char*) { return -1; }
};

void ClipboardController::SendLocalFiles(bool, uint64_t) {}
void ClipboardController::ApplyPendingFiles() {}
void ClipboardController::StopFiles() {}
void ClipboardController::ClearFileOffer() {}
void ClipboardController::RevokeFileOffers() {}
void ClipboardController::RevokeSessionFileOffers(const std::string&) {}

}  // namespace crossdesk

static bool PushTestEvent(SDL_Event*) { return true; }

#define _GUI_RUNTIME_H_
#define _RD_LOG_H_
#define LOG_WARN(...) ((void)0)
#define LOG_ERROR(...) ((void)0)
#define SDL_PushEvent PushTestEvent
#include "../src/gui/features/clipboard/clipboard_controller.cpp"

int main() {
  using namespace crossdesk;
  using Update = ClipboardController::LocalUpdate;
  namespace clip = web_clipboard;
#if defined(__linux__) && !defined(__OHOS__)
  Expect(SDL_Init(SDL_INIT_EVENTS), "could not start the SDL event queue");
#endif
  GuiRuntime owner;
  ClipboardController clipboard(owner);
  auto connect = [&](const std::string& id, const std::string& device) {
    auto session = std::make_shared<Session>();
    session->remote_id_ = id;
    session->device_preference_key_ = device;
    owner.remote_sessions_[id] = session;
    return session;
  };
  auto a = connect("lan-1", "device-a");
  auto b = connect("lan-2", "device-b");
  owner.controlled_remote_id_ = a->remote_id_;
  auto receive = [&](std::string_view packet) {
    std::thread([&] {
      clipboard.ReceiveNativeText(packet.data(), packet.size(), a->remote_id_, *a->peer_events_, a);
    }).join();
  };

  clipboard.Initialize(true);
  a->clipboard_focused_ = true;
  clipboard.HandleLocalUpdate();
  a->clipboard_focused_ = false;
  local = "local draft";
  Copied();
  clipboard.HandleLocalUpdate(Update::ExternalChange);
  receive("remote draft");
  clipboard.ApplyPendingRemoteText();
  Expect(local == "local draft", "unfocused host wrote to the controller clipboard");
  // A LAN reconnect changes the transport key, but the device is the same.
  owner.remote_sessions_.erase(a->remote_id_);
  a = connect("lan-3", "device-a");
  owner.controlled_remote_id_ = a->remote_id_;
  a->clipboard_focused_ = true;
  clipboard.HandleLocalUpdate();
  Expect(!clipboard.PreparePaste().reading && a->sent.empty(), "refocus sent stale paused text");
  a->clipboard_focused_ = false;
  b->clipboard_focused_ = true;
  clipboard.HandleLocalUpdate();
  Expect(b->sent == std::vector{local}, "host copy cancelled another device's delivery");

  // With a recipient, the local copy has already been queued for device A.
  local = "already sampled";
  Copied();
  clipboard.HandleLocalUpdate(Update::ExternalChange);
  receive(clip::Frame(clip::kText, 0, 6, 0, "abc"));
  b->clipboard_focused_ = false;
  a->clipboard_focused_ = true;
  Expect(!clipboard.PreparePaste(false).reading, "paste waited for superseded pending text");
  clipboard.PreparePaste();
  Expect(a->sent.empty(), "paste sent stale pending text");

  // The queued copy can be older than the sequence seen at receipt if the
  // user copied twice between UI samples. Neither copy should reach A.
  a->clipboard_focused_ = false;
  a->last_focused_stream_ = true;
  local = "queued copy";
  Copied();
  clipboard.HandleLocalUpdate(Update::ExternalChange);
  local = "unsampled copy";
  Copied();
  receive("newer host copy");
  a->clipboard_focused_ = true;
#ifndef _WIN32
  // Windows also waits for a fresh sample whenever its sequence changes.
  Expect(!clipboard.PreparePaste(false).reading, "an older pending copy blocked paste");
#endif
  clipboard.PreparePaste();
  Expect(a->sent.empty(), "paste sent stale unsampled text");

  // A later copy, even with identical bytes, wins over an earlier host copy.
  a->clipboard_focused_ = false;
  receive("another remote copy");
  // No UI drain or poll between receipt and the next copy.
  Copied();
  a->clipboard_focused_ = true;
  clipboard.PreparePaste();
  Expect(a->sent == std::vector{local}, "host copy suppressed a later copy before the next poll");
  a->sent.clear();
  a->clipboard_focused_ = false;
  local = "new draft";
  Copied();
  clipboard.HandleLocalUpdate(Update::ExternalChange);
  receive(clip::Frame(clip::kText, 0, 6, 3, "def"));
  receive(clip::Frame(clip::kText, 0, 2, 0, "bad"));
  receive(clip::Frame(clip::kRead, 1));
  receive("");
  auto& channels = a->peer_events_->channels;
  channels.SetSupport(a->remote_id_, true, true);
  const auto receipt = channels.StartWrite(a->remote_id_, 0);
  receive(clip::Frame(clip::kApplied, receipt->id));
  Expect(receipt->state == ClipboardTextChannels::WriteState::Applied, "unfocused ACK lost");
  channels.SetSupport(a->remote_id_, true);
  a->clipboard_focused_ = true;
  clipboard.PreparePaste();
  Expect(a->sent == std::vector{local}, "continuation or ACK invalidated a later local copy");

  receive(clip::Frame(clip::kText, 0, 6, 0, "abc"));
  receive(clip::Frame(clip::kText, 0, 6, 3, "def"));
  clipboard.ApplyPendingRemoteText();
  Expect(local == "abcdef", "focused clipboard did not assemble text");

  a->clipboard_focused_ = false;
  a->last_focused_stream_ = false;
  a->sent.clear();
  clipboard.SetDeviceSyncEnabled(a->device_preference_key_, false);
  receive("disabled device");
  clipboard.SetDeviceSyncEnabled(a->device_preference_key_, true);
  local = "after resume";
  Copied();
  clipboard.HandleLocalUpdate(Update::ExternalChange);
  a->clipboard_focused_ = true;
  clipboard.PreparePaste();
  Expect(a->sent == std::vector{local}, "device resume lost the next local copy");

  for (bool sampling : {false, true}) {
    a->sent.clear();
    a->last_focused_stream_ = sampling;
    a->clipboard_focused_ = false;
    local = "earlier local";
    Copied();
    receive("newer host");
    clipboard.HandleLocalUpdate(Update::ExternalChange);
    a->clipboard_focused_ = true;
    clipboard.PreparePaste();
    Expect(a->sent.empty(), "a delayed notification replayed an earlier local copy");

    a->clipboard_focused_ = false;
    receive("host before local");
    local = "later local";
    Copied();
    clipboard.HandleLocalUpdate(Update::ExternalChange);
    a->clipboard_focused_ = true;
    clipboard.PreparePaste();
    Expect(a->sent == std::vector{local}, "host suppressed a newer local copy");

    a->sent.clear();
    a->clipboard_focused_ = false;
    receive("host before identical local copy");
    Copied();
    a->clipboard_focused_ = true;
    clipboard.HandleLocalUpdate();  // Refocus before draining the event.
    clipboard.HandleLocalUpdate(Update::ExternalChange);
    clipboard.PreparePaste();
    Expect(a->sent == std::vector{local}, "identical re-copy must be sent exactly once");

    a->sent.clear();
    Expect(clipboard.SetLocalTextWithoutSync("own write"), "local write failed");
#if defined(__linux__) && !defined(__OHOS__)
    Copied(true);  // Another owner notification after SDL_SetClipboardText returned.
#endif
    clipboard.HandleLocalUpdate(Update::ExternalChange);
    clipboard.PreparePaste();
    Expect(a->sent.empty(), "own clipboard notification echoed to the host");
  }
  clipboard.SetSyncEnabled(false);
  local = "during pause";
  Copied();
  clipboard.SetSyncEnabled(true);
  clipboard.HandleLocalUpdate(Update::ExternalChange);
  Expect(a->sent.empty(), "resume published clipboard contents from the pause");
#if defined(__linux__) || defined(__OHOS__)
  copy_during_read = true;
  Expect(clipboard.PreparePaste().reading && a->sent.empty(), "paste accepted a mixed snapshot");
  Expect(!clipboard.PreparePaste().reading && a->sent == std::vector{local},
         "paste did not retry the newer copy");
  a->sent.clear();
#endif
#if defined(__linux__) && !defined(__OHOS__)
  a->clipboard_focused_ = false;
  a->last_focused_stream_ = false;
  clipboard.HandleLocalUpdate();
  local = "copy without X11 notification";
  a->clipboard_focused_ = true;
  clipboard.PreparePaste();
  Expect(a->sent == std::vector{local}, "missed X11 notification disabled fallback sampling");
#endif
  clipboard.Shutdown();
#if defined(__linux__) && !defined(__OHOS__)
  SDL_Quit();
#endif
  return 0;
}
