#include "features/input/keyboard_controller.h"

#include <remote_action.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "minirtc.h"
#if defined(__linux__) && !defined(__OHOS__)
#include "platform.h"
#include "platform/linux/input/unicode_hex_input.h"
#endif
#include "rd_log.h"
#include "runtime/gui_runtime.h"
#include "windows_key_metadata.h"
#ifdef __APPLE__
#include "platform/macos/input/macos_modifier_keys.h"
#endif
#if _WIN32
#include "desktop_transition_policy.h"
#include "interactive_desktop.h"
#include "service_host.h"
#include "platform/windows/input/windows_input_injector.h"
#include "platform/windows/input/windows_text_input.h"
#endif

namespace crossdesk {
namespace {

constexpr uint32_t kHeartbeatIntervalMs = 500;
constexpr uint32_t kRemoteReleaseTimeoutMs = 2500;
constexpr uint32_t kReleaseRetryIntervalMs = 250;

#if defined(__linux__) && !defined(__OHOS__)
bool IsSingleLayoutCharacter(const std::string& text) {
  const char* next = text.data();
  size_t remaining = text.size();
  const auto ch = SDL_StepUTF8(&next, &remaining);
  // Keep Space, Tab, Return and multi-character commits free of modifiers.
  return remaining == 0 && ch > 0x20 && (ch < 0x7f || ch >= 0xa0);
}
#endif

int NormalizeWindowsModifierVk(int key_code, uint32_t scan_code,
                               bool extended) {
#if _WIN32
  if (key_code != 0x10 && key_code != 0x11 && key_code != 0x12) {
    return key_code;
  }

  UINT scan_code_with_prefix = static_cast<UINT>(scan_code & 0xFF);
  if (extended) {
    scan_code_with_prefix |= 0xE000;
  }
  const UINT normalized_vk =
      MapVirtualKeyW(scan_code_with_prefix, MAPVK_VSC_TO_VK_EX);
  return normalized_vk != 0 ? static_cast<int>(normalized_vk) : key_code;
#else
  (void)scan_code;
  (void)extended;
  return key_code;
#endif
}

void PopulateWindowsKeyMetadataFromVk(int key_code, uint32_t* scan_code_out,
                                      bool* extended_out) {
  if (!scan_code_out || !extended_out) {
    return;
  }
  if (LookupWindowsKeyMetadataFromVk(key_code, scan_code_out, extended_out)) {
    return;
  }
#if _WIN32
  const UINT scan_code =
      MapVirtualKeyW(static_cast<UINT>(key_code), MAPVK_VK_TO_VSC_EX);
  if (scan_code != 0) {
    *scan_code_out = static_cast<uint32_t>(scan_code & 0xFF);
    *extended_out = (scan_code & 0xFF00) != 0;
    return;
  }
#endif
}

#if _WIN32
bool IsTransientSecureDesktopInputFailure(const nlohmann::json& response,
                                          bool is_down) {
  return response.is_object() &&
         response.value("error", std::string()) == "send_input_failed" &&
         response.value("code", 0u) == ERROR_ACCESS_DENIED &&
         !is_down;
}
#endif

}  // namespace

KeyboardController::KeyboardController(GuiRuntime& owner) : owner_(owner) {}

void KeyboardController::TrackPressedKey(int key_code, bool is_down,
                                         uint32_t scan_code, bool extended,
                                         bool preserve_metadata) {
  std::lock_guard<std::mutex> lock(pressed_keys_mutex_);
  UpdatePressedKey(pressed_keys_, {key_code, scan_code, extended, preserve_metadata},
                   is_down);
}

bool KeyboardController::HasPressedKeys() {
  std::lock_guard lock(pressed_keys_mutex_);
  return !pressed_keys_.empty() || !consumed_shortcuts_.empty();
}

bool KeyboardController::IsKeyPressed(int key_code) {
  std::lock_guard lock(pressed_keys_mutex_);
  return pressed_keys_.count({key_code, false}) != 0;
}

bool KeyboardController::HasWindowPress(int key_code) {
  // pressed_keys_ only includes forwarded keys. A pending paste and the
  // keystrokes queued behind it must still receive their window releases.
  for (auto it = paste_queue_.rbegin(); it != paste_queue_.rend(); ++it) {
    if (std::holds_alternative<DeferredKeyRelease>(*it)) return false;
    const auto* event = std::get_if<CapturedKeyboardQueue::Event>(&*it);
    if (event && event->key.key_code == key_code) return event->key.is_down;
  }
  return consumed_shortcuts_.count({key_code, false}) ||
         key_code == suppressed_paste_key_ || IsKeyPressed(key_code);
}

void KeyboardController::SendCapturedEvent(const CapturedKeyboardQueue::Event& event) {
#ifdef __APPLE__
  if (event.system_key != MacSystemKey::None) {
    if (!MacRelayActive() || owner_.privacy_.Snapshot().input_blocked) return;
    if (!paste_queue_.empty()) {
      QueueAfterPaste(event);
      return;
    }
    // Mission Control needs the remote Windows key. Depending on the layout
    // that can be Command, Control or Option, including during a held chord.
    const auto target = owner_.FindRemoteSession(owner_.controlled_remote_id_);
    const bool task_view = event.system_key == MacSystemKey::MissionControl;
    if (!target || (task_view && IsKeyPressed(0x09))) return;
    const bool swap = owner_.config_center_ && owner_.config_center_->IsSwapMacosCtrlCmd();
    bool win_held = false;
    int win = 0;
    {
      std::lock_guard lock(target->remote_version_mutex_);
      if (target->remote_platform_ != HostPlatform::Windows) return;
      for (auto key : target->key_mapper_.Held()) {
        const int family = KeyChord::Family(key.key_value);
        if (family == 0x11) return;
        if (family == 0x5B) win_held = true;
      }
      if (!win_held) {
        for (int key : {0x5B, 0xA2, 0xA4}) {
          auto preview = target->key_mapper_;
          const auto edges = preview.Apply({size_t(key), 0, false}, true, target->key_profile_, swap);
          if (edges.size() == 1 && edges[0].down && KeyChord::Family(edges[0].key.key_value) == 0x5B) {
            win = key;
            break;
          }
        }
        if (!win) return;
      }
    }
    if (!win_held) SendKeyCommand(win, true);
    if (task_view) {
      SendKeyCommand(0x09, true, 0x0F);
      SendKeyCommand(0x09, false, 0x0F);
    }
    if (!win_held) SendKeyCommand(win, false);
    return;
  }
#endif
  const auto& key = event.key;
  if (event.text.empty())
    SendKeyCommand(key.key_code, key.is_down, key.scan_code, key.extended, key.preserve_metadata);
  else
    SendText(event.text, event.relay_target);
}

void KeyboardController::SendText(const std::string& text, const std::string& relay_target) {
  file_paste_.reset();
  if (!paste_queue_.empty()) {
    QueueAfterPaste(CapturedKeyboardQueue::Event{{}, text, relay_target});
    return;
  }
  if (!relay_target.empty() && owner_.privacy_.Snapshot().input_blocked) return;
  RemoteAction action{};
  action.type = ControlType::text_input;
  action.text = text;
  owner_.SendRemoteInput(std::move(action), 0, false, relay_target);
}

#ifdef _WIN32
bool KeyboardController::UpdateShortcutRelay(
    const std::optional<ShortcutRelay::Session>& session, bool toggle,
    const std::function<bool()>& still_current) {
  const auto target = owner_.FindRemoteSession(owner_.controlled_remote_id_);
  if (!session || !target || session->target != target->remote_id_ ||
      (toggle && !relay_target_.expired()) || (!toggle && target != relay_target_.lock())) {
    StopShortcutRelay();
    return false;
  }
  if (toggle) {
    relay_target_ = target;
    relay_generation_ = session->input_generation;
    shortcut_relay_.Start(*session, owner_.config_center_->LocalShortcuts());
  }
  const auto batch = shortcut_relay_.Drain(*session);
  if (!batch) {
    StopShortcutRelay();
    return false;
  }
  for (auto input : *batch) {
    // Focus, privacy and either connection can change while draining.
    if (!still_current()) {
      StopShortcutRelay();
      return false;
    }
    // Do not treat an incoming shortcut as a local command, clipboard
    // gesture or file paste.
    input.preserve_metadata = true;
    ForwardKey(input);
  }
  return true;
}

void KeyboardController::StopShortcutRelay() {
  shortcut_relay_.Stop();
  const auto target = relay_target_.lock();
  relay_target_.reset();
  if (!target || relay_pressed_.empty() ||
      target->input_generation_ != relay_generation_ ||
      owner_.controlled_remote_id_ != target->remote_id_ ||
      owner_.FindRemoteSession(target->remote_id_) != target) {
    relay_pressed_.clear();
    return;
  }
  for (auto release : ReconcileKeyboardState(relay_pressed_, {}))
    ForwardKey(release);
  SendHeartbeat(true);
}
#endif

void KeyboardController::ReleaseKeysOnPointerLeave() {
  // Finishing a cross-display drop leaves the source window without changing
  // focus. Keep its modifiers, endpoint and up in order behind the paste.
  if (std::any_of(paste_queue_.begin(), paste_queue_.end(), [](const DeferredInput& event) {
        const auto* pointer = std::get_if<DeferredPointer>(&event);
        return pointer && pointer->drop_ready;
      })) {
    QueueAfterPaste(DeferredKeyRelease{});
  } else {
    ForceReleasePressedKeys();
  }
}

void KeyboardController::ForceReleasePressedKeys(bool switching_display) {
#ifdef _WIN32
  StopShortcutRelay();
#endif
  file_paste_.reset();
  auto cancelled = std::exchange(paste_queue_, {});
  paste_receipt_.reset();
  suppressed_paste_key_ = 0;
  if (!switching_display) {
    consumed_shortcuts_.clear();
    window_shift_ = {};
  }
  // Only a press sent before the paste needs a matching release. Never send
  // the drop point of an entirely unsent gesture during a focus reset.
  unsigned unsent = 0;
  for (const auto& event : cancelled) {
    const auto* pointer = std::get_if<DeferredPointer>(&event);
    if (!pointer) continue;
    const int index = MouseButtonIndex(pointer->mouse.flag);
    if (index < 0) continue;
    const unsigned bit = 1u << index;
    if (!IsMouseButtonUp(pointer->mouse.flag)) {
      unsent |= bit;
    } else if (unsent & bit) {
      unsent &= ~bit;
    } else {
      ReplayPointer(*pointer, /*reset=*/true);
    }
  }
#if defined(__linux__) && !defined(__OHOS__)
  wayland_keyboard_.ClearPressed();
#endif
  PressedKeys pressed_keys;
  {
    std::lock_guard<std::mutex> lock(pressed_keys_mutex_);
    pressed_keys.swap(pressed_keys_);
#ifdef __APPLE__
    window_typing_keys_.clear();
    modifier_holds_ = {};
#endif
  }

  for (const auto& [id, key] : pressed_keys) {
    // Release the old display's keys, but keep a held Ctrl local so another
    // Tab cycles again. A focus change still clears all shortcut state.
    if (switching_display && !key.preserve_metadata && IsKeyboardModifier(key.key_code))
      consumed_shortcuts_.insert(id);
    ForwardKey({key.key_code, false, key.scan_code, key.extended,
                key.preserve_metadata});
  }
  SendHeartbeat(true);
}

void KeyboardController::RecoverCapturedState(const CapturedKeyboardQueue::Batch& batch) {
  // A local release can be lost when the captured input queue overflows.
  std::erase_if(consumed_shortcuts_, [&](const auto& key) { return !batch.pressed.count(key); });
  std::vector<KeyboardInput> changes;
  {
    std::lock_guard lock(pressed_keys_mutex_);
    changes = ReconcileKeyboardState(pressed_keys_, batch.pressed);
#ifdef __APPLE__
    modifier_holds_ = batch.modifiers;
#endif
  }
  for (const auto& event : changes) {
#ifdef __APPLE__
    // Modifier ownership was restored from the snapshot above.
    if (IsKeyboardModifier(event.key_code)) {
      ForwardKey(event);
      continue;
    }
#endif
    SendKeyCommand(event.key_code, event.is_down, event.scan_code,
                    event.extended, event.preserve_metadata);
  }
  SendHeartbeat(true);
}

void KeyboardController::SendHeartbeat(bool force, KeyboardLocks locks) {
  const uint32_t now = static_cast<uint32_t>(SDL_GetTicks());
  if (!force && now - last_heartbeat_tick_ < kHeartbeatIntervalMs) {
    return;
  }

  RemoteAction action{};
  action.type = ControlType::keyboard_state;
  action.keyboard_locks = locks;
  action.ks.seq = ++state_sequence_;
  {
    std::lock_guard<std::mutex> lock(pressed_keys_mutex_);
    size_t index = 0;
    const auto append = [&](const PressedKeys& keys, bool relay) {
      for (const auto& [id, key] : keys) {
        if (relay && pressed_keys_.count(id)) continue;
        action.keyboard_relayed |= key.preserve_metadata;
        if (index >= kMaxKeyboardStateKeys) {
          LOG_WARN("Keyboard heartbeat truncated");
          break;
        }
        action.ks.pressed_keys[index].key_value =
            static_cast<size_t>(key.key_code);
        action.ks.pressed_keys[index].scan_code = key.scan_code;
        action.ks.pressed_keys[index].extended = key.extended;
        ++index;
      }
    };
    append(pressed_keys_, false);
#ifdef _WIN32
    append(relay_pressed_, true);
#endif
    action.ks.pressed_count = index;
  }

  owner_.SendRemoteInput(action);
  last_heartbeat_tick_ = now;
}

WindowShiftState::Held KeyboardController::HeldShift() {
  std::lock_guard lock(pressed_keys_mutex_);
  const auto held = [&](int key) {
    if (consumed_shortcuts_.count({key, false})) return true;
#ifdef __APPLE__
    return modifier_holds_.Local(key);
#else
    return pressed_keys_.count({key, false}) != 0;
#endif
  };
  return {held(WindowShiftState::kLeft), held(WindowShiftState::kRight)};
}

#if defined(__linux__) && !defined(__OHOS__)
void KeyboardController::ObserveWaylandKey(uint64_t surface, uint32_t seat,
                                          WaylandKeyEvent kind, uint32_t value,
                                          uint64_t order) {
  wayland_keyboard_.Observe(surface, seat, kind, value, order);
  if (kind == WaylandKeyEvent::Modifiers || kind == WaylandKeyEvent::Leave)
    SyncWaylandShift(false);
}

void KeyboardController::SyncWaylandShift(bool infer) {
  if (!wayland_keyboard_.Active()) return;
  if (!wayland_keyboard_.ShiftActive()) {
    ReleaseInferredWindowShift();
  } else if (infer) {
    window_shift_.Sync(true, true, HeldShift(),
                       [this](int key, bool down) { SendKeyCommand(key, down); });
  }
}

void KeyboardController::SendWaylandKey(KeyboardKey key, bool down) {
  if (key.key_code == WindowShiftState::kLeft ||
      key.key_code == WindowShiftState::kRight) {
    window_shift_.Forward(key.key_code, down, false, HeldShift(),
                          [this](int vk, bool pressed) { SendKeyCommand(vk, pressed); });
    return;
  }
  SyncWaylandShift(down && WindowShiftState::CanInferForKey(key.key_code));
  SendKeyCommand(key.key_code, down, key.scan_code, key.extended);
}
#endif

void KeyboardController::SendWindowKey(int key_code, bool is_down, bool shift,
                                       [[maybe_unused]] bool altgr, const std::string& text,
                                       [[maybe_unused]] bool prefer_key) {
  bool send_text = !text.empty();
  uint32_t scan_code = 0;
#if defined(__linux__) && !defined(__OHOS__)
  std::function<void()> commit;
  if (send_text) commit = [&] { SendText(text); };
  prefer_key = prefer_key && !IsKeyPressed(0xA5);  // Right Alt may select a layout character.
  if (wayland_keyboard_.Forward(key_code, is_down, altgr, commit, prefer_key)) return;
  // A Wayland text commit outside a physical key event has no matching key-up.
  if (prefer_key && !wayland_keyboard_.Active()) send_text = false;
#elif defined(_WIN32)
  // The window handles typing when the native hook is disabled or unavailable.
  if (prefer_key && is_down && !HasWindowPress(VK_RMENU)) send_text = false;
#elif defined(__APPLE__)
  if (!IsKeyboardModifier(key_code)) {
    const auto key = MacWindowTypingKey(is_down, send_text);
    if (key.key_code > 0) {
      key_code = key.key_code;
      scan_code = key.scan_code;
      send_text = false;
    }
  }
#endif
  if (send_text) {
    if (is_down) SendText(text);
    return;
  }
  if (key_code < 0) return;
  ForwardWindowKey(key_code, scan_code, is_down, shift);
}

void KeyboardController::ForwardWindowKey(int key_code, uint32_t scan_code, bool down, bool shift) {
  window_shift_.Forward(key_code, down, shift, HeldShift(),
                        [this, key_code, scan_code](int key, bool pressed) {
                          SendKeyCommand(key, pressed, key == key_code ? scan_code : 0);
                        });
}

void KeyboardController::SyncPointerShift(bool shift) {
#if defined(__linux__) && !defined(__OHOS__)
  if (wayland_keyboard_.Active()) {
    SyncWaylandShift(true);
    return;
  }
#endif
  window_shift_.Sync(shift, true, HeldShift(),
                     [this](int key, bool down) { SendKeyCommand(key, down); });
}

void KeyboardController::ReleaseInferredWindowShift() {
  window_shift_.ReleaseInferred(
      [this](int key, bool down) { SendKeyCommand(key, down); });
}

int KeyboardController::SendKeyCommand(int key_code, bool is_down,
                                       uint32_t scan_code, bool extended,
                                       bool preserve_metadata) {
  KeyboardInput input{key_code, is_down, scan_code, extended, preserve_metadata};
  if (!paste_queue_.empty()) {
    QueueAfterPaste(CapturedKeyboardQueue::Event{input, {}});
    return 0;
  }
  if (key_code == suppressed_paste_key_) {
    if (!is_down) suppressed_paste_key_ = 0;
    return 0;
  }
  if (is_down) file_paste_.reset();
  if (!preserve_metadata && HandleLocalShortcut(key_code, is_down, extended))
    return 0;
  if (is_down && IsPasteShortcut(key_code)) {
    auto step = ClipboardController::PasteStep::Sample;
#ifdef __OHOS__
    // Only a physical Ctrl+V can authorize a one-time pasteboard read.
    // Mapped shortcuts, held-key repeats and receipt polls are not gestures.
    if (key_code == 'V' && !IsKeyPressed('V') &&
        (IsKeyPressed(0x11) || IsKeyPressed(0xA2) || IsKeyPressed(0xA3)))
      step = ClipboardController::PasteStep::CtrlV;
#endif
    const auto sample = owner_.clipboard_.PreparePaste(step);
    if (sample.files && StartFilePaste(key_code, sample.copy_sequence)) return 0;
    if (sample.send_failed) {
      suppressed_paste_key_ = key_code;
      return 0;
    }
    if (sample.reading ||
        (sample.receipt && sample.receipt->state != ClipboardWriteReceipt::State::Applied)) {
      paste_receipt_ = sample.receipt;
      paste_generation_ = sample.generation;
      paste_sequence_ = sample.copy_sequence;
      paste_started_ = std::chrono::steady_clock::now();
      paste_queue_.push_back(CapturedKeyboardQueue::Event{input, {}});
      FlushPendingPaste();
      return 0;
    }
  }
#ifdef __APPLE__
  if (IsKeyboardModifier(key_code)) {
    std::lock_guard lock(pressed_keys_mutex_);
    if (!modifier_holds_.Update(key_code, is_down, preserve_metadata)) return 0;
    // Match the first down even if the other source sends the last up.
    const auto held = pressed_keys_.find({key_code, false});
    if (!is_down && held != pressed_keys_.end()) {
      input.scan_code = held->second.scan_code;
      input.extended = held->second.extended;
      input.preserve_metadata = held->second.preserve_metadata;
    }
  }
#endif
  ForwardKey(input);
  return 0;
}

bool KeyboardController::HandleLocalShortcut(int key, bool down, bool extended) {
  // Keep repeats and the release local even after the setting or mode changes.
  const auto id = KeyboardKey{key, 0, extended}.Id();
  if (consumed_shortcuts_.count(id)) {
    if (!down) consumed_shortcuts_.erase(id);
    return true;
  }
  if (!down || !local_shortcut_ || !owner_.config_center_ || key <= 0 || key > 255) return false;
  const auto& bindings = owner_.config_center_->LocalShortcuts();
  constexpr shortcuts::Action actions[]{
      shortcuts::ExitGame, shortcuts::CycleCursor, shortcuts::PreviousTab,
      shortcuts::NextTab, shortcuts::ToggleWindow,
#if !defined(_WIN32) && !defined(__APPLE__)
      // Windows and macOS handle fullscreen before IME / text conversion.
      shortcuts::Fullscreen,
#endif
  };
  if (std::none_of(std::begin(actions), std::end(actions), [&](auto action) {
        return (bindings[action] & shortcuts::kKeyMask) == key;
      })) return false;
  int chord;
  {
    std::lock_guard lock(pressed_keys_mutex_);
    if (pressed_keys_.count(id)) return false;
    const auto held = [&](int vk) {
      return pressed_keys_.count({vk, false}) || consumed_shortcuts_.count({vk, false});
    };
    chord = shortcuts::HeldModifiers(held) | key;
  }
  for (auto action : actions) {
    if (chord == bindings[action] && local_shortcut_(action)) {
      consumed_shortcuts_.insert(id);
      return true;
    }
  }
  return false;
}

bool KeyboardController::IsPasteShortcut(int key_code, bool plain_only) {
  const auto session = owner_.FindRemoteSession(owner_.controlled_remote_id_);
  if (!session || !session->CanSyncClipboard()) return false;
  std::lock_guard lock(session->remote_version_mutex_);
  if (key_code != 'V' && key_code != 0x2D && session->key_profile_.rules.empty()) return false;
  // Preview exactly the output chord that will be sent after clipboard sync.
  auto preview = session->key_mapper_;
  const bool mac = session->remote_platform_ == HostPlatform::MacOS;
  const bool swap = MacosModifierSwap::AppliesTo(session->remote_platform_) &&
                    owner_.config_center_->IsSwapMacosCtrlCmd();
  auto edges = preview.Apply({size_t(key_code), 0, false}, true, session->key_profile_, swap);
  unsigned mods = 0;
  for (auto key : preview.Held()) mods |= KeyChord::Bit(key.key_value);
  for (const auto& edge : edges) {
    if (!edge.down) continue;
    if (plain_only) {
      if (edge.key.key_value == 'V' && mods == KeyChord::Bit(mac ? 91 : 17)) return true;
      continue;
    }
    if (!mac && edge.key.key_value == 0x2D && (mods & KeyChord::Bit(0x10))) return true;
    if (edge.key.key_value == 'V' && (mods & (KeyChord::Bit(17) | KeyChord::Bit(91))) ==
        KeyChord::Bit(mac ? 91 : 17)) return true;
  }
  return false;
}

bool KeyboardController::StartFilePaste(int key_code, uint64_t sequence) {
  const auto session = owner_.FindRemoteSession(owner_.controlled_remote_id_);
  if (!session || owner_.gallery_group_control_id_ == session->remote_id_ ||
      !IsPasteShortcut(key_code, true)) return false;
  auto receipt = owner_.clipboard_.RequestFilePaste();
  if (!receipt) return false;  // Legacy peer or a platform using filesystem URLs.
  // Consume just this key and its release. Never hold Ctrl/Cmd or queue
  // unrelated keyboard and pointer events behind an arbitrarily long download.
  suppressed_paste_key_ = key_code;
  file_paste_ = PendingFilePaste{session, std::move(receipt), session->input_generation_.load(), sequence};
  return true;
}

void KeyboardController::FlushFilePaste() {
  if (!file_paste_) return;
  const auto& paste = *file_paste_;
  const auto session = paste.session.lock();
  using State = ClipboardWriteReceipt::State;
  const auto state = paste.receipt->state.load();
  if (!session || session->input_generation_ != paste.input_generation ||
      session != owner_.FindRemoteSession(owner_.controlled_remote_id_) ||
      owner_.gallery_group_control_id_ == session->remote_id_ || !session->IsFileClipboardTarget() ||
      !session->CanSyncClipboard() || !session->control_mouse_ || session->view_only_ ||
      session->closing_ || session->connection_status_ != MiniRtcConnectionConnected ||
      !owner_.clipboard_.FilePasteCurrent(*paste.receipt, paste.sequence)) {
    file_paste_.reset();
    return;
  }
  if (state == State::Pending) return;
  file_paste_.reset();
  if (state != State::Applied) return;

  // The physical modifier may have been released while waiting. Recreate
  // only the missing edge in the target layout, without changing the mapper.
  bool mac = false, held = false;
  {
    std::lock_guard lock(session->remote_version_mutex_);
    mac = session->remote_platform_ == HostPlatform::MacOS;
    for (const auto& key : session->key_mapper_.Held()) {
      if (KeyChord::Family(key.key_value) != (mac ? 0x5B : 0x11)) return;
      held = true;
    }
  }
  const auto send = [this](size_t key, uint32_t scan, bool down) {
    RemoteAction action{};
    action.type = ControlType::keyboard;
    action.k = {key, scan, false, down ? KeyFlag::key_down : KeyFlag::key_up};
    owner_.SendRemoteInput(action, 0, false, {}, GuiRuntime::InputSource::RemoteCommand);
  };
  if (!held) send(mac ? 0x5B : 0xA2, mac ? 0 : 0x1D, true);
  send('V', 0x2F, true);
  send('V', 0x2F, false);
  if (!held) send(mac ? 0x5B : 0xA2, mac ? 0 : 0x1D, false);
}

bool KeyboardController::DeferPointerForPaste(const RemoteAction& action, float wheel_delta,
                                              bool precise, std::function<bool()> drop_ready) {
  if (action.m.flag != MouseFlag::move) file_paste_.reset();
  if (paste_queue_.empty()) return false;
  DeferredPointer pointer{action.m, action.mouse_display, action.display_revision,
                          wheel_delta, precise, std::move(drop_ready)};
  auto* last = std::get_if<DeferredPointer>(&paste_queue_.back());
  if (last && last->display == pointer.display && last->revision == pointer.revision &&
      !last->mouse.relative && !pointer.mouse.relative &&
      last->mouse.flag == MouseFlag::move) {
    if (pointer.mouse.flag == MouseFlag::move) {
      *last = std::move(pointer);
      return true;
    }
    // Replay sends the final position over the reliable channel with the up.
    if (pointer.drop_ready && last->mouse.x == pointer.mouse.x && last->mouse.y == pointer.mouse.y)
      paste_queue_.pop_back();
  }
  QueueAfterPaste(std::move(pointer));
  return true;
}

bool KeyboardController::MarkDeferredDragDiscarded(std::deque<DeferredInput>::iterator end) {
  // Keep earlier completed gestures and intervening keyboard input in order.
  while (end != paste_queue_.begin()) {
    --end;
    auto* pointer = std::get_if<DeferredPointer>(&*end);
    if (!pointer) continue;
    if (pointer->mouse.flag == MouseFlag::left_up) break;
    if (pointer->mouse.flag != MouseFlag::left_down && pointer->mouse.flag != MouseFlag::move) continue;
    pointer->replay = DeferredPointer::Replay::Discard;
    if (pointer->mouse.flag == MouseFlag::left_down) return true;
  }
  return false;
}

bool KeyboardController::DiscardDeferredDrag() {
  const bool deferred_down = MarkDeferredDragDiscarded(paste_queue_.end());
  std::erase_if(paste_queue_, [](const DeferredInput& event) {
    const auto* pointer = std::get_if<DeferredPointer>(&event);
    return pointer && pointer->replay == DeferredPointer::Replay::Discard;
  });
  return deferred_down;
}

void KeyboardController::ReplayPointer(const DeferredPointer& pointer, bool reset) {
  if (pointer.replay == DeferredPointer::Replay::Discard) return;
  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m = pointer.mouse;
  action.mouse_display = pointer.display;
  action.display_revision = pointer.revision;
  if (!pointer.drop_ready) {
    owner_.SendRemoteInput(action, pointer.wheel_delta, pointer.precise);
  } else if (reset || pointer.replay == DeferredPointer::Replay::Cancel) {
    owner_.SendDragEscape(pointer.revision);
    owner_.SendRemoteInput(action, 0, false, {}, GuiRuntime::InputSource::RemoteCommand);
  } else if (PastePending()) {
    // A second paste started during replay. Keep the original window check.
    QueueAfterPaste(pointer);
  } else {
    owner_.SendDisplayDrop(action);
  }
}

void KeyboardController::QueueAfterPaste(DeferredInput event) {
  paste_queue_.push_back(std::move(event));
  if (paste_queue_.size() > 512) {
    owner_.clipboard_.ReportPasteFailure("input queue full");
    ForceReleasePressedKeys();
    return;
  }
  FlushPendingPaste();
}

void KeyboardController::FlushPendingPaste() {
  if (paste_queue_.empty()) return;
  const auto sample = owner_.clipboard_.PreparePaste(paste_receipt_ ?
      ClipboardController::PasteStep::AwaitWrite : ClipboardController::PasteStep::Sample);
  if (!paste_receipt_) paste_receipt_ = sample.receipt;
  // A pending read or transport retry can precede the write receipt.
  if (!paste_sequence_) paste_sequence_ = sample.copy_sequence;
  using State = ClipboardWriteReceipt::State;
  const bool superseded = sample.generation != paste_generation_ ||
                          (sample.copy_sequence && sample.copy_sequence != paste_sequence_) ||
                          (!sample.reading && sample.receipt != paste_receipt_);
  auto state = paste_receipt_ ? paste_receipt_->state.load() : State::Applied;
  if (!superseded && (sample.reading || state == State::Pending)) {
    // Allow the Windows write retry window plus a round trip. Large copies
    // can still be in transit on a slow connection when the user pastes.
    const auto wait = sample.image || sample.bytes > kMaxClipboardBytes
        ? std::chrono::seconds(5)
        : ClipboardTextChannels::kWriteTimeout + std::chrono::milliseconds(500);
    if (std::chrono::steady_clock::now() - paste_started_ < wait) return;
    // Do not restart the full wait on every key repeat or subsequent paste.
    // A late ACK for this exact copy can still enable a future paste.
    if (state == State::Pending &&
        paste_receipt_->state.compare_exchange_strong(state, State::TimedOut))
      state = State::TimedOut;
  }

  // Validate the destination before replaying even the press. If the host
  // already owns it, replace the drop with an ordered cancellation.
  for (auto it = paste_queue_.begin(); it != paste_queue_.end(); ++it) {
    auto* pointer = std::get_if<DeferredPointer>(&*it);
    if (pointer && pointer->drop_ready && !pointer->drop_ready())
      pointer->replay = MarkDeferredDragDiscarded(it) ? DeferredPointer::Replay::Discard
                                                     : DeferredPointer::Replay::Cancel;
  }

  // Heartbeats describe only forwarded keys. On failure suppress the source
  // press and repeats until release, then deliver subsequent typing in order.
  auto queued = std::exchange(paste_queue_, {});
  const auto paste_key = std::get<CapturedKeyboardQueue::Event>(queued.front()).key;
  paste_receipt_.reset();
  if (sample.send_failed || sample.reading || superseded || state != State::Applied) {
    suppressed_paste_key_ = paste_key.key_code;
    if (!sample.send_failed && !superseded) {
      if (sample.reading) {
        owner_.clipboard_.ReportPasteFailure("local read or send timed out", paste_sequence_);
      } else {
        owner_.clipboard_.ReportPasteFailure(
            state == State::Rejected ? "write rejected" : "acknowledgment timed out");
      }
    }
  } else if (!sample.files || !StartFilePaste(paste_key.key_code, sample.copy_sequence)) {
    ForwardKey(paste_key);
  }
  queued.pop_front();
  for (const auto& event : queued) {
    if (const auto* key_event = std::get_if<CapturedKeyboardQueue::Event>(&event)) {
      SendCapturedEvent(*key_event);
    } else if (const auto* pointer = std::get_if<DeferredPointer>(&event)) {
      ReplayPointer(*pointer);
    } else if (paste_queue_.empty()) {
      ForceReleasePressedKeys();
    } else {
      // An earlier event in this batch started another pending paste.
      QueueAfterPaste(DeferredKeyRelease{});
    }
  }
}

void KeyboardController::ForwardKey(const KeyboardInput& input) {
  auto [key_code, is_down, scan_code, extended, preserve_metadata] = input;
  if (scan_code == 0 && !preserve_metadata) {
    PopulateWindowsKeyMetadataFromVk(key_code, &scan_code, &extended);
  }
#if _WIN32
  key_code = NormalizeWindowsModifierVk(key_code, scan_code, extended);
  const KeyboardKey key{key_code, scan_code, extended, preserve_metadata};
  if (preserve_metadata) {
    UpdatePressedKey(relay_pressed_, key, is_down);
    if (pressed_keys_.count(key.Id())) return;
  } else if (relay_pressed_.count(key.Id())) {
    TrackPressedKey(key_code, is_down, scan_code, extended, false);
    return;
  }
#endif

  if (is_down && IsKeyboardLock(key_code)) {
    if (IsKeyPressed(key_code)) return;
    // Both messages use the ordered keyboard channel. Publish the released
    // state before a fresh press so a host can repair a missing key-up first.
    SendHeartbeat(true);
  }

  RemoteAction action{};
  action.type = ControlType::keyboard;
  action.k.flag = is_down ? KeyFlag::key_down : KeyFlag::key_up;
  action.k.key_value = key_code;
  action.k.scan_code = scan_code;
  action.k.extended = extended;
  action.keyboard_relayed = preserve_metadata;
#ifdef _WIN32
  action.keyboard_relayed |= !relay_pressed_.empty();
#endif
  owner_.SendRemoteInput(action);
#ifdef _WIN32
  if (preserve_metadata) return;
#endif
  TrackPressedKey(key_code, is_down, scan_code, extended, preserve_metadata);
  if (key_code == 0x1B && is_down) escape_pressed_ = true;
}

#ifdef __APPLE__
static CGEventFlags MacModifierForVk(int vk, CGEventFlags* family = nullptr) {
  for (const auto& pair : kMacModifierPairs) {
    const auto& [left, right] = pair.sides;
    // The macOS injector maps generic Shift, Ctrl and Alt to the left key.
    if (vk != left.vk && vk != right.vk && !(pair.generic_vk && vk == pair.generic_vk))
      continue;
    if (family) *family = pair.aggregate | left.mask | right.mask;
    return pair.aggregate | (vk == right.vk ? right.mask : left.mask);
  }
  return 0;
}

static CGEventFlags MacModifierFlags(const PressedKeys& held, int excluding = 0) {
  CGEventFlags flags = 0;
  for (const auto& [id, key] : held)
    if (key.key_code != excluding) flags |= MacModifierForVk(key.key_code);
  return flags;
}

void KeyboardController::RelayKey(RemoteState& state, KeyboardKey key, bool down) {
  const auto id = key.Id();
  const KeyboardInput input{key.key_code, down, key.scan_code, key.extended, true};
  const bool held = state.relayed_keys.count(id) != 0;
  UpdatePressedKey(state.relayed_keys, key, down);
  if (IsKeyboardModifier(input.key_code)) {
    if (held == down) return;
    // Multiple controllers share one relay source on the UI thread.
    for (const auto& [_, peer] : remote_states_)
      if (&peer != &state && peer.relayed_keys.count(id)) return;
  }
  owner_.devices_.QueueRelayedKey(input);
}

void KeyboardController::ReleaseRelayedKeys(RemoteState& state) {
  while (!state.relayed_keys.empty())
    RelayKey(state, state.relayed_keys.begin()->second, false);
}

void KeyboardController::SetMacRelayTarget(const std::string& target_id) {
  std::lock_guard lock(remote_input_mutex_);
  if (mac_relay_target_ == target_id) return;
  for (auto& [_, state] : remote_states_) ReleaseRelayedKeys(state);

  const bool blocked = owner_.privacy_.Snapshot().input_blocked;
  for (auto& [remote_id, state] : remote_states_) {
    if (blocked || !owner_.IsAuthorizedController(remote_id)) continue;
    const bool relay = !target_id.empty() && target_id != remote_id;
    for (auto it = state.pressed_keys.begin(); it != state.pressed_keys.end();) {
      const auto& [id, key] = *it++;
      // Only held modifiers follow focus. Replaying ordinary or lock keys
      // could repeat a shortcut or toggle Caps Lock on the new host.
      if (!IsKeyboardModifier(key.key_code)) continue;
      const bool local = state.local_keys.count(id) != 0;
      if (relay) {
        if (local) {
          if (!InjectRemoteKey(key.key_code, false, key.scan_code, key.extended, &state))
            continue;
          state.local_keys.erase(id);
        }
        RelayKey(state, key, true);
      } else if (!local) {
        if (InjectRemoteKey(key.key_code, true, key.scan_code, key.extended, &state)) {
          state.local_keys[id] = key;
          pending_key_releases_.Supersede(id);
        } else {
          // Let the next upstream heartbeat retry this missing press.
          state.pressed_keys.erase(id);
        }
      }
    }
  }
  mac_relay_target_ = target_id;
  mac_relay_active_ = !target_id.empty();
}
#endif

bool KeyboardController::UpdateRemoteKey(const std::string& remote_id, RemoteState& state,
                                         const KeyboardInput& input, [[maybe_unused]] bool terminal) {
  const KeyboardKey key{input.key_code, input.scan_code, input.extended};
#ifdef _WIN32
  if (shortcut_relay_.Route(remote_id, input, state.pressed_keys, state.routed, terminal)) {
    // No native injection took place. Do not retire a pending local key-up.
    UpdatePressedKey(state.pressed_keys, key, input.is_down);
    return true;
  }
#endif
  if (!ApplyRemoteKey(remote_id, state, input)) return false;
  pending_key_releases_.Supersede(key.Id());
  UpdatePressedKey(state.pressed_keys, key, input.is_down);
  return true;
}

bool KeyboardController::ApplyRemoteKey(const std::string& remote_id,
                                        RemoteState& state,
                                        const KeyboardInput& input) {
#ifdef __APPLE__
  const int code = input.key_code;
  const bool down = input.is_down;
  const KeyboardKey key{code, input.scan_code, input.extended};
  const auto id = key.Id();
  const auto relayed = state.relayed_keys.find(id);
  const auto local = state.local_keys.find(id);
  if (down) {
    const bool should_relay =
        !mac_relay_target_.empty() && mac_relay_target_ != remote_id &&
        !owner_.privacy_.Snapshot().input_blocked;
    if (relayed != state.relayed_keys.end() ||
        (!state.pressed_keys.count(id) && should_relay)) {
      RelayKey(state, key, true);
      return true;
    }
    // A held key whose relay ended is released on the old target. Its
    // remaining repeats must not start a new press on this Mac.
    if (local == state.local_keys.end() && state.pressed_keys.count(id)) return true;
    if (!InjectRemoteKey(code, true, input.scan_code, input.extended, &state))
      return false;
    state.local_keys[id] = key;
    return true;
  }
  if (relayed != state.relayed_keys.end()) {
    RelayKey(state, relayed->second, false);
    return true;
  }
  if (local != state.local_keys.end()) {
    if (!InjectRemoteKey(code, false, local->second.scan_code,
                         local->second.extended, &state)) return false;
    state.local_keys.erase(local);
  }
  return true;
#else
  (void)remote_id;
  (void)state;
  return InjectRemoteKey(input.key_code, input.is_down, input.scan_code,
                         input.extended);
#endif
}

bool KeyboardController::InjectRemoteKey(int key_code, bool is_down,
                                         uint32_t scan_code, bool extended,
                                         [[maybe_unused]] const RemoteState* sender) {
#ifdef __APPLE__
  const KeyboardKey key{key_code, scan_code, extended};
  // Ordinary keys use only this sender's local chord. Cleanup runs after the
  // sender has been removed, so it has no shortcut modifiers of its own.
  CGEventFlags flags = sender ? MacModifierFlags(sender->local_keys, key_code) : 0;
  CGEventFlags family = 0;
  if (const auto changing = MacModifierForVk(key_code, &family)) {
    // Modifier edges describe a shared physical keyboard. Post one down and
    // one final up per side, including generic/left aliases and disconnects.
    if (is_down && sender && sender->local_keys.count(key.Id())) return true;
    for (const auto& [_, peer] : remote_states_)
      if (&peer != sender) flags |= MacModifierFlags(peer.local_keys) & family;
    if ((flags & changing) == changing) return true;
    if (is_down) flags |= changing;
  }
  return owner_.devices_.SendMacKeyboardCommand(key, is_down, flags);
#else
#if _WIN32
  if (owner_.privacy_.Engaged() && !IsWindowsPrivacyDesktopAvailable()) {
    owner_.privacy_.SuspendForDesktop();
  }
  if (owner_.is_server_mode_ || !owner_.WindowsInputStage().empty()) {
    return DispatchDesktopInput(
        [&] {
          return SelectWindowsInputRoute(owner_.windows_consent_ui_.load(),
                                         owner_.local_service_available_.load());
        },
        [&] {
          SetLastError(ERROR_SUCCESS);
          const bool sent = owner_.devices_.SendKeyboardCommand(
              key_code, is_down, scan_code, extended);
          return LocalInputResult(sent, 1, GetLastError());
        },
        [&]() -> DesktopInputResult {
          const std::string response = SendCrossDeskSecureDesktopKeyInput(
              key_code, is_down, scan_code, extended, 1000);
          const auto json = nlohmann::json::parse(response, nullptr, false);
          if (!json.is_object() || !json.value("ok", false)) {
            const std::string error =
                json.is_object() ? json.value("error", "") : "";
            const auto failure = DesktopInputResult::ServiceFailure(error);
            if (failure.retry == DesktopInputRetry::on_change) return failure;
            if (IsTransientSecureDesktopInputFailure(json, is_down)) {
              LOG_INFO(
                  "Secure desktop keyboard injection transient failure, "
                  "key_code={}, is_down={}, response={}",
                  key_code, is_down, response);
              // The release was not injected. Keep it tracked so cleanup can
              // retry on the ordinary desktop after the transition.
              return {};
            }

            if (ShouldLogWindowsInputFailure())
              LOG_WARN("Windows service keyboard injection failed, stage={}, "
                       "is_down={}, response={}", owner_.WindowsInputStage(), is_down, response);
            return failure;
          }
          return {true};
        });
  }
#endif
  return owner_.devices_.SendKeyboardCommand(key_code, is_down, scan_code,
                                             extended);
#endif
}

InputOutcome KeyboardController::ApplyRemoteEvent(const std::string& remote_id,
                                          const RemoteAction& action) {
  std::lock_guard input_lock(remote_input_mutex_);
  const KeyboardKey key{static_cast<int>(action.k.key_value), action.k.scan_code,
                        action.k.extended};
  const bool is_down = action.k.flag == KeyFlag::key_down;
  auto& state = remote_states_[remote_id];
  bool terminal = action.keyboard_relayed;
#ifdef _WIN32
  terminal |= owner_.privacy_.Snapshot().input_blocked;
#else
  // Older Windows controllers send Unicode in scan_code even to non-Windows
  // hosts. It is a commit, never a physical press or a heartbeat hold.
  if (key.key_code == kVkPacket) {
    state.last_seen_tick = static_cast<uint32_t>(SDL_GetTicks());
    if (!is_down) return InputOutcome::ignored;
    char utf8[4];
    const int length = state.packet.Decode(key.scan_code, utf8);
    if (!length) return InputOutcome::ignored;
    return ApplyRemoteTextLocked(remote_id, std::string(utf8, length));
  }
  state.packet.Reset();
#endif
#if defined(__linux__) && !defined(__OHOS__)
  // Only an explicit down from the same peer can repeat a press. Heartbeats
  // reconcile held keys separately and must never generate extra keystrokes.
  if (is_down && !IsKeyboardModifier(key.key_code) &&
      !IsKeyboardLock(key.key_code)) {
    const auto held = state.pressed_keys.find(key.Id());
    if (held != state.pressed_keys.end() &&
        owner_.devices_.NeedsKeyRepeatRelease()) {
      const auto& previous = held->second;
      if (!InjectRemoteKey(previous.key_code, false, previous.scan_code,
                           previous.extended)) {
        state.last_seen_tick = static_cast<uint32_t>(SDL_GetTicks());
        return InputOutcome::failed;
      }
      // If the new down fails, the next heartbeat can restore the press.
      state.pressed_keys.erase(held);
    }
  }
#elif defined(__APPLE__)
  // macOS toggles its HID lock explicitly. Deduplicate against this peer's
  // reconciled keys, which are also cleared on disconnect.
  if (key.key_code == kVkCapsLock &&
      is_down == (state.pressed_keys.count(key.Id()) != 0)) {
    state.last_seen_tick = static_cast<uint32_t>(SDL_GetTicks());
    return InputOutcome::applied;
  }
#endif
  const bool applied = UpdateRemoteKey(
      remote_id, state, {key.key_code, is_down, key.scan_code, key.extended}, terminal);
  state.last_seen_tick = static_cast<uint32_t>(SDL_GetTicks());
  return applied ? InputOutcome::applied : InputOutcome::failed;
}

InputOutcome KeyboardController::ApplyRemoteText(const std::string& remote_id,
                                         const std::string& text) {
  std::lock_guard input_lock(remote_input_mutex_);
#ifndef _WIN32
  if (auto it = remote_states_.find(remote_id); it != remote_states_.end())
    it->second.packet.Reset();
#endif
  return ApplyRemoteTextLocked(remote_id, text);
}

InputOutcome KeyboardController::ApplyRemoteTextLocked(const std::string& remote_id,
                                                       const std::string& text) {
  if (!owner_.IsAuthorizedController(remote_id)) return InputOutcome::ignored;
#ifdef __APPLE__
  if (!mac_relay_target_.empty() && mac_relay_target_ != remote_id) {
    if (text.empty() || owner_.privacy_.Snapshot().input_blocked) return InputOutcome::ignored;
    owner_.devices_.QueueRelayedText(text, mac_relay_target_);
    return InputOutcome::applied;
  }
#endif
  if (!owner_.devices_.SupportsTextInput()) return InputOutcome::failed;
#if defined(__linux__) && !defined(__OHOS__)
  const bool wayland = IsWaylandSession();
  if (wayland && LinuxUnicodeHexInputEnabled()) {
    // The shortcut must not run with a key held by any remote peer.
    if (!pending_key_releases_.Empty()) return InputOutcome::failed;
    for (const auto& peer : remote_states_) {
      if (!peer.second.pressed_keys.empty()) return InputOutcome::failed;
    }
    TextInputContext context;
    context.can_continue = [&] {
      return owner_.remote_input_.CanContinueInput(remote_id) &&
             owner_.IsAuthorizedController(remote_id);
    };
    context.defer_release = [&](int vk, std::function<bool()> retry) {
      pending_key_releases_.Queue(remote_id, KeyboardKey{vk}, std::move(retry));
    };
    return owner_.devices_.SendTextCommand(text, context)
               ? InputOutcome::applied : InputOutcome::failed;
  }
#endif
#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
  // Layout modifiers such as AltGr must not turn the resolved character
  // into a host shortcut. Restore the controller's held keys afterward.
  auto& state = remote_states_[remote_id];
  state.last_seen_tick = static_cast<uint32_t>(SDL_GetTicks());
  bool keep_shift = false;
#if defined(__linux__) && !defined(__OHOS__)
  // Releasing and restoring XKB Shift turns one chord into two Shift taps for IMEs.
  keep_shift = !wayland && IsSingleLayoutCharacter(text);
#endif
  auto outcome = InputOutcome::failed;
  const bool restored = WithModifiersReleased(state, keep_shift,
      [&] { outcome = InjectRemoteText(text); });
  return restored ? outcome : InputOutcome::failed;
#else
  return InjectRemoteText(text);
#endif
}

#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
bool KeyboardController::WithModifiersReleased(RemoteState& state, bool keep_shift,
                                               const std::function<void()>& send) {
  auto& held = state.pressed_keys;
  std::vector<KeyboardKey> released;
  released.reserve(held.size());
  bool ready = true;
  for (const auto& [id, key] : held) {
    if (!IsKeyboardModifier(key.key_code)) continue;
#ifdef _WIN32
    if (!ShortcutRelay::HeldLocally(held, state.routed, id)) continue;
#endif
    if (keep_shift && KeyChord::Family(key.key_code) == 0x10) continue;
    if (!InjectRemoteKey(key.key_code, false, key.scan_code, key.extended)) {
      ready = false;
      break;
    }
    released.push_back(key);
  }
  if (ready) send();
  for (const auto& key : released) {
    if (!InjectRemoteKey(key.key_code, true, key.scan_code, key.extended)) {
      held.erase(key.Id());
      ready = false;
    }
  }
  return ready;
}
#endif

InputOutcome KeyboardController::InjectRemoteText(const std::string& text) {
#if _WIN32
  std::vector<INPUT> inputs;
  if (!BuildWindowsTextInputs(text, inputs)) return InputOutcome::failed;
  if (owner_.privacy_.Engaged() && !IsWindowsPrivacyDesktopAvailable())
    owner_.privacy_.SuspendForDesktop();
  const bool injected = DispatchDesktopInput(
      [&] {
        return SelectWindowsInputRoute(owner_.windows_consent_ui_.load(),
                                       owner_.local_service_available_.load());
      },
      [&] {
        const UINT sent = SendWindowsTextInputs(
            inputs, [](INPUT* batch, UINT count) {
              return SendInputOnUserDesktop(batch, count);
            });
        return LocalInputResult(sent, inputs.size(), GetLastError());
      },
      [&]() -> DesktopInputResult {
        const auto response = SendCrossDeskSecureDesktopTextInput(text, 1000);
        const auto json = nlohmann::json::parse(response, nullptr, false);
        if (json.is_object() && json.value("ok", false)) return {true};
        const std::string error =
            json.is_object() ? json.value("error", "") : "invalid_response";
        // No text or raw reply in diagnostics; commits may be passwords.
        if (ShouldLogWindowsInputFailure())
          LOG_WARN("Secure desktop text injection failed: error={}", error);
        return DesktopInputResult::ServiceFailure(error);
      });
  return injected ? InputOutcome::applied : InputOutcome::failed;
#else
  if (!owner_.devices_.SendTextCommand(text)) {
    LOG_WARN("Failed to inject committed remote text");
    return InputOutcome::failed;
  }
  return InputOutcome::applied;
#endif
}

InputOutcome KeyboardController::ApplyRemoteState(const std::string& remote_id,
                                          const RemoteAction& action) {
  std::lock_guard input_lock(remote_input_mutex_);
  auto& state = remote_states_[remote_id];
  if (action.ks.seq != 0 && state.last_seq != 0 &&
      static_cast<int32_t>(action.ks.seq - state.last_seq) <= 0) {
    return InputOutcome::ignored;
  }

  state.last_seq = action.ks.seq;
  state.last_seen_tick = static_cast<uint32_t>(SDL_GetTicks());
  state.keyboard_state_seen = true;
  bool terminal = action.keyboard_relayed;
#ifdef _WIN32
  terminal |= owner_.privacy_.Snapshot().input_blocked;
  if (terminal) shortcut_relay_.Stop(remote_id);
#endif

  PressedKeys desired_keys;
  const size_t count =
      (std::min)(action.ks.pressed_count, kMaxKeyboardStateKeys);
  for (size_t index = 0; index < count; ++index) {
    const auto& wire = action.ks.pressed_keys[index];
#ifndef _WIN32
    if (wire.key_value == kVkPacket) continue;
#endif
    const KeyboardKey key{static_cast<int>(wire.key_value), wire.scan_code,
                          wire.extended};
    desired_keys[key.Id()] = key;
  }
  const auto changes = ReconcileKeyboardState(state.pressed_keys, desired_keys);
  bool can_press = true;
  bool applied = true;
  for (const auto& key : changes) {
    if (key.is_down && !can_press) continue;
    if (!UpdateRemoteKey(remote_id, state, key, terminal)) {
      // Do not replay a shortcut with a stale/missing modifier. The next
      // heartbeat will retry from the state that was actually injected.
      can_press = false;
      applied = false;
    }
  }
#ifdef _WIN32
  // A takeover arrives on the ordered keyboard channel before typing. Repair
  // stale holds first and never interpret a held lock key as a toggle request.
  const auto& locks = action.keyboard_locks;
  if (applied && !locks.Empty() && desired_keys.empty() &&
      IsCurrentSessionUserDesktopActive()) {
    // The input worker has no message loop. Refresh its input queue before
    // reading the toggle bit, and leave a physical press alone.
    MSG message{};
    PeekMessageW(&message, nullptr, WM_KEYFIRST, WM_KEYLAST, PM_NOREMOVE | PM_NOYIELD);
    // Never synthesize a local shortcut such as Ctrl+Scroll Lock (Break).
    for (int modifier : {VK_CONTROL, VK_SHIFT, VK_MENU, VK_LWIN, VK_RWIN}) {
      if (GetAsyncKeyState(modifier) < 0) return InputOutcome::applied;
    }
    const auto sync = [&](int vk, std::optional<bool> requested) {
      if (!requested || GetAsyncKeyState(vk) < 0 ||
          ((GetKeyState(vk) & 1) != 0) == *requested) return true;
      const KeyboardKey key{vk};
      if (!InjectRemoteKey(vk, true, 0, false)) return false;
      pending_key_releases_.Supersede(key.Id());
      if (!InjectRemoteKey(vk, false, 0, false)) {
        // The next heartbeat or disconnect must retry only the release.
        UpdatePressedKey(state.pressed_keys, key, true);
        return false;
      }
      return true;
    };
    applied = sync(VK_CAPITAL, locks.caps) && sync(VK_NUMLOCK, locks.num) &&
              sync(VK_SCROLL, locks.scroll);
  }
#endif
  return applied ? InputOutcome::applied : InputOutcome::failed;
}

#if defined(__APPLE__) || defined(_WIN32)
bool KeyboardController::CancelLocalDrag(const std::string& remote_id) {
  // Cancel on the host that owns the drag, even when typing is relayed.
  std::lock_guard lock(remote_input_mutex_);
  const KeyboardKey escape{0x1b, 0x01, false};
  for (const auto& [_, state] : remote_states_) {
#ifdef __APPLE__
    if (state.local_keys.count(escape.Id())) return true;
#else
    if (ShortcutRelay::HeldLocally(state.pressed_keys, state.routed, escape.Id())) return true;
#endif
  }
  bool cancelled = false;
  const auto send = [&] {
    if (!InjectRemoteKey(escape.key_code, true, escape.scan_code, false)) return;
    cancelled = true;
    pending_key_releases_.Supersede(escape.Id());
    if (!InjectRemoteKey(escape.key_code, false, escape.scan_code, false))
      pending_key_releases_.Queue(remote_id, escape, {});
  };
#ifdef _WIN32
  // Ctrl+Escape opens Start and Alt+Escape switches windows. Never release a
  // local user's modifiers. Retry cleanup when their chord has ended.
  RemoteState empty;
  const auto it = remote_states_.find(remote_id);
  auto& state = it == remote_states_.end() ? empty : it->second;
  unsigned owned = 0;
  for (const auto& [id, key] : state.pressed_keys) {
    if (ShortcutRelay::HeldLocally(state.pressed_keys, state.routed, id))
      owned |= KeyChord::Bit(key.key_code);
  }
  for (int vk : {VK_CONTROL, VK_SHIFT, VK_MENU, VK_LWIN, VK_RWIN})
    if (!(owned & KeyChord::Bit(vk)) && GetAsyncKeyState(vk) < 0) return false;
  // Once Escape was posted, a failed modifier restore must not post it twice.
  WithModifiersReleased(state, false, send);
#else
  send();
#endif
  return cancelled;
}
#endif

#ifdef __APPLE__
uint64_t KeyboardController::RemotePointerModifierFlags(
    const std::string& remote_id) {
  std::lock_guard lock(remote_input_mutex_);
  const auto state = remote_states_.find(remote_id);
  return state == remote_states_.end() ? 0 : MacModifierFlags(state->second.pressed_keys);
}
#endif

bool KeyboardController::ReleaseRemotePressedKeys(const std::string& remote_id,
                                                  const char* reason) {
  std::lock_guard input_lock(remote_input_mutex_);
  return ReleaseRemotePressedKeysLocked(remote_id, reason);
}

bool KeyboardController::ReleaseRemotePressedKeysLocked(
    std::string remote_id, const char* reason) {
#ifdef _WIN32
  shortcut_relay_.Stop(remote_id);
#endif
  const auto state_it = remote_states_.find(remote_id);
  if (state_it != remote_states_.end()) {
#ifdef __APPLE__
    ReleaseRelayedKeys(state_it->second);
    const auto& keys = state_it->second.local_keys;
#else
#ifdef _WIN32
    // Only release keys actually injected on this desktop. Forwarded
    // keys are released on the old stream by its UI owner.
    for (const auto& [id, _] : state_it->second.routed)
      state_it->second.pressed_keys.erase(id);
#endif
    const auto& keys = state_it->second.pressed_keys;
#endif
    if (!keys.empty()) {
      LOG_WARN("Releasing {} remote keyboard keys, reason={}", keys.size(),
               reason ? reason : "unknown");
    }
    // Stage before erasing: subsequent dispatcher retries must still see the
    // keys if injection fails, even though active/heartbeat state is gone.
    pending_key_releases_.Queue(remote_id, keys);
    remote_states_.erase(state_it);
  }
  const bool released = pending_key_releases_.ReleaseController(
      remote_id, [this](const KeyboardKey& key) {
        return InjectRemoteKey(key.key_code, false, key.scan_code, key.extended);
      });
#if defined(__linux__) && !defined(__OHOS__)
  owner_.devices_.FinishWaylandKeyboardSession();
#endif
  return released;
}

void KeyboardController::ReleaseAllRemotePressedKeys(const char* reason) {
  std::lock_guard input_lock(remote_input_mutex_);
  auto ids = pending_key_releases_.ControllerIds();
  for (const auto& [id, _] : remote_states_) ids.push_back(id);
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  // A failure remains pending; shutdown must never spin until it succeeds.
  for (const auto& id : ids) ReleaseRemotePressedKeysLocked(id, reason);
}

void KeyboardController::CheckRemoteTimeouts() {
  // Do not stall the UI while a transport thread waits on desktop IPC.
  std::unique_lock input_lock(remote_input_mutex_, std::try_to_lock);
  if (!input_lock.owns_lock()) return;
  const uint32_t now = static_cast<uint32_t>(SDL_GetTicks());
  // Retain failed releases in ordinary mode as well as privacy mode. Retry
  // only on the ordinary desktop, never through the security UI helper.
  if (!pending_key_releases_.Empty() &&
      (last_release_retry_tick_ == 0 ||
       now - last_release_retry_tick_ >= kReleaseRetryIntervalMs)
#ifdef _WIN32
      && IsCurrentSessionUserDesktopActive()
#endif
  ) {
    last_release_retry_tick_ = now;
    pending_key_releases_.RetryAll([this](const KeyboardKey& key) {
#ifdef __APPLE__
      return InjectRemoteKey(key.key_code, false, key.scan_code, key.extended);
#else
      return owner_.devices_.SendKeyboardCommand(
          key.key_code, false, key.scan_code, key.extended);
#endif
    });
  }

  // Keep the timeout decision and release under the same lock, so a fresh
  // heartbeat cannot arrive between selecting a stale peer and clearing it.
  for (auto it = remote_states_.begin(); it != remote_states_.end();) {
    auto& state = it->second;
    if (state.pressed_keys.empty() || now - state.last_seen_tick <= kRemoteReleaseTimeoutMs) {
      ++it;
      continue;
    }
    bool expire = state.keyboard_state_seen;
#ifdef _WIN32
    expire |= !state.routed.empty();
#endif
    if (expire) {
      const auto expired = it++;
      ReleaseRemotePressedKeysLocked(expired->first, "keyboard_heartbeat_timeout");
      continue;
    }
#ifdef __APPLE__
    // A peer that never sent a snapshot cannot reconcile a lost modifier up.
    // Expire only its idle modifiers, preserving ordinary long presses.
    state.last_seen_tick = now;
    for (auto held = state.pressed_keys.begin(); held != state.pressed_keys.end();) {
      const auto& key = held->second;
      if (IsKeyboardModifier(key.key_code) &&
          ApplyRemoteKey(it->first, state, {key.key_code, false, key.scan_code, key.extended}))
        held = state.pressed_keys.erase(held);
      else
        ++held;
    }
#endif
    ++it;
  }
}

}  // namespace crossdesk
