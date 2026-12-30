#ifndef CROSSDESK_GUI_KEYBOARD_CONTROLLER_H_
#define CROSSDESK_GUI_KEYBOARD_CONTROLLER_H_

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>

#include <remote_action.h>

#include "captured_keyboard_queue.h"
#include "features/clipboard/clipboard_text_channels.h"
#include "input_outcome.h"
#include "local_shortcuts.h"
#include "pending_key_releases.h"
#ifdef _WIN32
#include "shortcut_relay.h"
#endif
#include "unicode_key_packet.h"
#include "window_shift_state.h"
#if defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/input/wayland_keyboard_state.h"
#endif

namespace crossdesk {

class GuiRuntime;
namespace gui_detail {
struct RemoteSession;
}
#ifdef __APPLE__
struct MacWindowKeyMonitor;
#endif

// Synchronizes local and remote keyboard state, including heartbeat recovery
// for keys whose key-up event was lost during a connection interruption.
class KeyboardController {
public:
  explicit KeyboardController(GuiRuntime &owner);

  int SendKeyCommand(int key_code, bool is_down, uint32_t scan_code = 0,
                     bool extended = false, bool preserve_metadata = false);
#ifdef __APPLE__
  void SetMacRelayTarget(const std::string& target_id);
  bool MacRelayActive() const { return mac_relay_active_; }
  void MonitorMacDeadKeys(std::function<bool(bool held)> can_forward);
#endif
#ifdef _WIN32
  bool UpdateShortcutRelay(const std::optional<ShortcutRelay::Session>& session,
                           bool toggle, const std::function<bool()>& still_current);
#endif
  // Native capture and window key events are drained on the UI thread.
  void SendCapturedEvent(const CapturedKeyboardQueue::Event& event);
  void SetLocalShortcutHandler(std::function<bool(shortcuts::Action)> handler) {
    local_shortcut_ = std::move(handler);
  }
  bool TakeEscapePress() { return std::exchange(escape_pressed_, false); }
  void SendWindowKey(int key_code, bool is_down, bool shift, bool altgr = false,
                     const std::string& text = {}, bool prefer_key = false);
#if defined(__linux__) && !defined(__OHOS__)
  bool UsesWaylandWindow() const { return wayland_keyboard_.Active(); }
  void SetWaylandSurface(void* surface) {
    wayland_keyboard_.SetSurface(reinterpret_cast<uintptr_t>(surface));
  }
  void ObserveWaylandKey(uint64_t surface, uint32_t seat, WaylandKeyEvent kind,
                         uint32_t value, uint64_t order);
#endif
  void SyncPointerShift(bool shift);
  void ReleaseInferredWindowShift();
  bool HasPressedKeys();
  bool IsKeyPressed(int key_code);
  bool HasWindowPress(int key_code);
  bool ShortcutHeld(int key) const {
    return consumed_shortcuts_.count({key, false}) || consumed_shortcuts_.count({key, true});
  }
  void SendText(const std::string& text, const std::string& relay_target = {});
  void FlushPendingPaste();
  void FlushFilePaste();
  bool PastePending() const { return !paste_queue_.empty(); }
  bool DeferPointerForPaste(const RemoteAction& action, float wheel_delta, bool precise,
                            std::function<bool()> drop_ready = {});
  // Returns true if the matching left-down was also waiting for the paste.
  bool DiscardDeferredDrag();
  void ReleaseKeysOnPointerLeave();
  void ForceReleasePressedKeys(bool switching_display = false);
  void RecoverCapturedState(const CapturedKeyboardQueue::Batch& batch);
  void SendHeartbeat(bool force, KeyboardLocks locks = {});
  InputOutcome ApplyRemoteEvent(const std::string &remote_id,
                        const RemoteAction &remote_action);
  InputOutcome ApplyRemoteText(const std::string& remote_id, const std::string& text);
  InputOutcome ApplyRemoteState(const std::string &remote_id,
                        const RemoteAction &remote_action);
  bool ReleaseRemotePressedKeys(const std::string &remote_id,
                                const char *reason);
  void ReleaseAllRemotePressedKeys(const char* reason);
  void CheckRemoteTimeouts();
#ifdef __APPLE__
  uint64_t RemotePointerModifierFlags(const std::string& remote_id);
#endif
#if defined(__APPLE__) || defined(_WIN32)
  bool CancelLocalDrag(const std::string& remote_id);
#endif

private:
  struct RemoteState {
    PressedKeys pressed_keys;
#ifndef _WIN32
    UnicodeKeyPacket packet;
#endif
    uint32_t last_seq = 0;
    uint32_t last_seen_tick = 0;
    bool keyboard_state_seen = false;
#ifdef _WIN32
    ShortcutRelay::Holds routed;
#endif
#ifdef __APPLE__
    PressedKeys local_keys;
    PressedKeys relayed_keys;
#endif
  };

#if defined(__linux__) && !defined(__OHOS__)
  void SendWaylandKey(KeyboardKey key, bool down);
  void SyncWaylandShift(bool infer);
  WaylandKeyboardState wayland_keyboard_{[this](KeyboardKey key, bool down) { SendWaylandKey(key, down); }};
#endif
  WindowShiftState::Held HeldShift();
  void ForwardWindowKey(int key_code, uint32_t scan_code, bool down, bool shift);
  bool HandleLocalShortcut(int key, bool down, bool extended);
  bool IsPasteShortcut(int key_code, bool plain_only = false);
  bool StartFilePaste(int key_code, uint64_t sequence);
  void ForwardKey(const KeyboardInput& key);
#ifdef __APPLE__
  std::shared_ptr<MacWindowKeyMonitor> dead_key_monitor_;
  KeyboardKey MacWindowTypingKey(bool down, bool send_text);
  std::unordered_map<uint16_t, KeyboardKey> window_typing_keys_;
  void RelayKey(RemoteState& state, KeyboardKey key, bool down);
  void ReleaseRelayedKeys(RemoteState& state);
  MacModifierHolds modifier_holds_;
#endif
  struct DeferredPointer {
    Mouse mouse;
    int display;
    uint64_t revision;
    float wheel_delta;
    bool precise;
    std::function<bool()> drop_ready;
    enum class Replay { Send, Discard, Cancel } replay = Replay::Send;
  };
  struct DeferredKeyRelease {};
  using DeferredInput = std::variant<CapturedKeyboardQueue::Event, DeferredPointer, DeferredKeyRelease>;
  bool MarkDeferredDragDiscarded(std::deque<DeferredInput>::iterator end);
  void ReplayPointer(const DeferredPointer& pointer, bool reset = false);
  void QueueAfterPaste(DeferredInput event);
  std::deque<DeferredInput> paste_queue_;
  std::shared_ptr<ClipboardWriteReceipt> paste_receipt_;
  struct PendingFilePaste {
    std::weak_ptr<gui_detail::RemoteSession> session;
    std::shared_ptr<ClipboardWriteReceipt> receipt;
    uint64_t input_generation, sequence;
  };
  std::optional<PendingFilePaste> file_paste_;
  std::chrono::steady_clock::time_point paste_started_;
  uint64_t paste_generation_ = 0;
  uint64_t paste_sequence_ = 0;
  int suppressed_paste_key_ = 0;
  void TrackPressedKey(int key_code, bool is_down, uint32_t scan_code,
                       bool extended, bool preserve_metadata);
  InputOutcome InjectRemoteText(const std::string& text);
#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
  bool WithModifiersReleased(RemoteState& state, bool keep_shift, const std::function<void()>& send);
#endif
  InputOutcome ApplyRemoteTextLocked(const std::string& remote_id, const std::string& text);
  bool InjectRemoteKey(int key_code, bool is_down, uint32_t scan_code,
                       bool extended, const RemoteState* sender = nullptr);
  bool UpdateRemoteKey(const std::string& remote_id, RemoteState& state,
                       const KeyboardInput& input, bool terminal);
  bool ApplyRemoteKey(const std::string& remote_id, RemoteState& state,
                      const KeyboardInput& input);
  // Caller holds remote_input_mutex_. Copy the id because this erases state.
  bool ReleaseRemotePressedKeysLocked(std::string remote_id, const char* reason);

#ifdef _WIN32
  void StopShortcutRelay();
  ShortcutRelay shortcut_relay_;
  // UI thread only. Keep physical holds independent from incoming shortcuts.
  std::weak_ptr<gui_detail::RemoteSession> relay_target_;
  uint64_t relay_generation_ = 0;
  PressedKeys relay_pressed_;
#endif
  GuiRuntime &owner_;
  PressedKeys pressed_keys_;
  WindowShiftState window_shift_;
  std::function<bool(shortcuts::Action)> local_shortcut_;
  std::set<KeyboardKeyId> consumed_shortcuts_;
  bool escape_pressed_ = false;
  std::mutex pressed_keys_mutex_;
  uint32_t state_sequence_ = 0;
  uint32_t last_heartbeat_tick_ = 0;
  std::unordered_map<std::string, RemoteState> remote_states_;
#ifdef __APPLE__
  std::string mac_relay_target_;
  std::atomic<bool> mac_relay_active_{false};
#endif
  // Guards all remote key state and serializes injection, cleanup and retries.
  std::mutex remote_input_mutex_;
  // Successful new input supersedes cleanup of an older press of that key.
  PendingKeyReleases pending_key_releases_;
  uint32_t last_release_retry_tick_ = 0;
};

} // namespace crossdesk

#endif // CROSSDESK_GUI_KEYBOARD_CONTROLLER_H_
