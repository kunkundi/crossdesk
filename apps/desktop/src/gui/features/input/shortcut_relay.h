#ifndef CROSSDESK_SHORTCUT_RELAY_H_
#define CROSSDESK_SHORTCUT_RELAY_H_

#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "keyboard_state.h"
#include "local_shortcuts.h"
#include "unicode_key_packet.h"

namespace crossdesk {

// The input worker owns each controller's key history. The UI owns the
// destination and drains only events from the explicitly selected session.
class ShortcutRelay {
 public:
  struct Session {
    std::string controller;
    uint64_t connection;
    std::string target;
    uint64_t input_generation;
    bool operator==(const Session&) const = default;
  };
  // Retain ownership through key-up, even if focus was lost and the same
  // session was re-enabled in the meantime. Never inject a tail on the bridge.
  using Holds = std::map<KeyboardKeyId, uint64_t>;

  // A routed press stays in the upstream snapshot until key-up, even after
  // cancellation. It was never injected on this desktop.
  static bool HeldLocally(const PressedKeys& pressed, const Holds& routed, KeyboardKeyId id) {
    return pressed.count(id) && !routed.count(id);
  }

  void Start(Session session, const shortcuts::Bindings& bindings) {
    std::lock_guard lock(mutex_);
    Reset();
    if (session.controller.empty() || !session.connection || session.target.empty() ||
        session.controller == session.target) return;
    ++generation_;
    session_ = std::move(session);
    bindings_ = bindings;
  }

  void Stop(const std::string& peer = {}) {
    std::lock_guard lock(mutex_);
    if (session_ && (peer.empty() || peer == session_->controller || peer == session_->target))
      Reset();
  }

  // True means the bridge must not inject this edge locally. Only Ctrl,
  // Alt and Win start shortcuts. Shift-only typing stays on the normal path.
  bool Route(const std::string& peer, const KeyboardInput& input,
             const PressedKeys& pressed, Holds& routed, bool terminal = false) {
    std::lock_guard lock(mutex_);
    // Check the marker under the same lock as Start. A user click racing
    // delivery of a terminal edge must not authorize another hop.
    if (terminal && session_ && session_->controller == peer) Reset();
    const bool enabled = session_ && session_->controller == peer;
    if (!enabled && routed.empty()) return false;
    const KeyboardKey key{input.key_code, input.scan_code, input.extended};
    const auto id = key.Id();
    if (const auto held = routed.find(id); held != routed.end()) {
      const bool current = enabled && held->second == generation_;
      if (!input.is_down) routed.erase(held);
      if (current && (!input.is_down || !IsKeyboardModifier(key.key_code))) {
        Queue(input);
        if (!input.is_down && IsKeyboardModifier(key.key_code) && !HasModifier(routed))
          MirrorShift(pressed, false);
      }
      return true;
    }
    const int vk = key.key_code;
    if (IsShift(vk)) {
      // Shift can precede Ctrl and outlive it. Mirror it for the duration
      // of the shortcut without moving its original press off this host.
      if (enabled && HasModifier(routed) && (input.is_down != bool(pressed.count(id))))
        Queue(input);
      return false;
    }
    if (!input.is_down || pressed.count(id) || vk < 0x08 || vk >= 0xFF ||
        vk == kVkPacket || IsKeyboardLock(vk)) return false;
    const bool modifier = IsKeyboardModifier(vk);
    const int mods = shortcuts::HeldModifiers([&](int code) { return pressed.count({code, false}); });
    if (!modifier && !(mods & (shortcuts::kCtrl | shortcuts::kAlt | shortcuts::kMeta))) return false;
    for (const auto& [other, value] : pressed) {
      if (!IsKeyboardModifier(value.key_code) || IsShift(value.key_code)) continue;
      const auto owner = routed.find(other);
      if (owner == routed.end()) return false;  // Chord began on the bridge.
      if (!enabled || owner->second != generation_) {
        routed[id] = 0;  // Wait out the cancelled chord, including repeats.
        return true;
      }
    }
    if (!enabled) return false;
    const int chord = mods | vk;
    if (chord == bindings_[shortcuts::ExitGame] ||
        chord == bindings_[shortcuts::ReleaseGallery] ||
        chord == bindings_[shortcuts::PrivacyUnlock]) {
      routed[id] = 0;
      return true;
    }
    if (modifier && !HasModifier(routed)) MirrorShift(pressed, true);
    routed[id] = generation_;
    Queue(input);
    return true;
  }

  // Absence tells the UI to release the previous destination. An empty batch
  // means the selection is still valid and must not be re-armed by focus.
  std::optional<std::vector<KeyboardInput>> Drain(const Session& current) {
    std::lock_guard lock(mutex_);
    if (!session_ || *session_ != current) {
      Reset();
      return {};
    }
    return std::exchange(pending_, {});
  }

 private:
  static bool IsShift(int vk) { return vk == 0x10 || vk == 0xA0 || vk == 0xA1; }

  bool HasModifier(const Holds& routed) const {
    for (const auto& [id, generation] : routed)
      if (generation == generation_ && IsKeyboardModifier(id.first)) return true;
    return false;
  }

  void MirrorShift(const PressedKeys& pressed, bool down) {
    for (const auto& [_, key] : pressed)
      if (IsShift(key.key_code)) Queue({key.key_code, down, key.scan_code, key.extended});
  }

  void Queue(const KeyboardInput& input) {
    if (!session_) return;
    if (pending_.size() >= 512) {
      Reset();  // UI releases only keys that actually reached the target.
      return;
    }
    pending_.push_back(input);
  }

  void Reset() {
    session_.reset();
    pending_.clear();
  }

  std::mutex mutex_;
  std::optional<Session> session_;
  uint64_t generation_ = 0;
  shortcuts::Bindings bindings_{};
  std::vector<KeyboardInput> pending_;
};

}  // namespace crossdesk

#endif
