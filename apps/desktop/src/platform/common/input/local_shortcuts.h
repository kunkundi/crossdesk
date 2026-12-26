/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-25
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _LOCAL_SHORTCUTS_H_
#define _LOCAL_SHORTCUTS_H_

#include <array>
#include <atomic>
#include <bitset>
#include <string>

namespace crossdesk::shortcuts {

// These indices also identify bits in the saved shortcut_disabled_mask.
enum Action {
  Fullscreen = 0, ExitGame = 1, ReleaseGallery = 2, PreviousTab = 3, NextTab = 4,
  ToggleWindow = 5, PrivacyUnlock = 6, CycleCursor = 7, Count
};
inline constexpr bool Available(int action) {
#ifdef __OHOS__
  return action != ToggleWindow && action != PrivacyUnlock;
#else
  return action < Count;
#endif
}
// The low byte is the local VK, before remote keyboard mapping. Zero is unbound.
using Bindings = std::array<int, Count>;
inline constexpr int kCtrl = 1 << 8, kAlt = 1 << 9, kShift = 1 << 10,
                     kMeta = 1 << 11, kGlobe = 1 << 12;
inline constexpr int kKeyMask = 0xff;
#ifdef __APPLE__
inline constexpr int kDefaultPrivacyUnlock = kCtrl | kAlt | kShift | 0x1B;
inline constexpr int kDefaultFullscreen = kGlobe | 'F';
inline constexpr int kPrimary = kMeta;
#else
inline constexpr int kDefaultPrivacyUnlock = kCtrl | kAlt | kShift | 0x7B;
#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
inline constexpr int kDefaultFullscreen = kCtrl | kAlt | 'F';
#else
inline constexpr int kDefaultFullscreen = 0;
#endif
inline constexpr int kPrimary = kCtrl;
#endif
inline constexpr Bindings kDefaults{
    kDefaultFullscreen, kCtrl | kAlt | 0x0D, kPrimary | kShift | 0x1B,
    kCtrl | kShift | 0x09, kCtrl | 0x09, kCtrl | kAlt | 'H', kDefaultPrivacyUnlock,
    kCtrl | kAlt | 'C'};

struct Settings {
  Bindings bindings = kDefaults;
  std::bitset<Count> disabled;

  // Keep the saved chords for editing. Input handlers and hints see only active ones.
  Bindings Active() const {
    auto active = bindings;
    for (int i = 0; i < Count; ++i)
      if (disabled[i] || !Available(i)) active[i] = 0;
    return active;
  }

  bool operator==(const Settings& other) const {
    return bindings == other.bindings && disabled == other.disabled;
  }
};

// Window events and the platform capture hook can run on different threads.
// Only the fullscreen shortcut has to be matched before native text conversion.
inline std::atomic<int> native_fullscreen{kDefaultFullscreen};

inline int Modifiers(bool ctrl, bool alt, bool shift, bool meta) {
  return (ctrl ? kCtrl : 0) | (alt ? kAlt : 0) | (shift ? kShift : 0) | (meta ? kMeta : 0);
}

template <typename Held>
int HeldModifiers(Held held) {
  return Modifiers(held(0xA2) || held(0xA3) || held(0x11),
                   held(0xA4) || held(0xA5) || held(0x12),
                   held(0xA0) || held(0xA1) || held(0x10), held(0x5B) || held(0x5C));
}

inline bool FunctionKey(int key) { return key >= 0x70 && key <= 0x7B; }

inline bool Valid(Action action, int chord) {
  if (!chord) return true;
  const int key = chord & kKeyMask;
  const int mods = chord & ~kKeyMask;
  int allowed = kCtrl | kAlt | kShift | kMeta;
#ifdef __APPLE__
  // Only the fullscreen handler sees Globe before conversion to window events.
  if (action == Fullscreen && !FunctionKey(key)) allowed |= kGlobe;
  // Option-only typing can arrive as composed text instead of a session key.
  if ((action == ExitGame || action == PreviousTab || action == NextTab ||
       action == ToggleWindow || action == CycleCursor) &&
      !(mods & (kCtrl | kMeta)) && (mods & kAlt) &&
      (key == 0x20 || (key >= '0' && key <= 'Z'))) return false;
#else
  (void)action;
#endif
  if (mods & ~allowed) return false;
  if (FunctionKey(key)) return true;
  // Keep normal typing, including shifted characters, available to the peer.
  return (mods & (kCtrl | kAlt | kMeta | kGlobe)) &&
         ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9') ||
          key == 0x09 || key == 0x0D || key == 0x1B || key == 0x20);
}

inline bool Conflict(const Bindings& values) {
  for (int i = 0; i < Count; ++i)
    for (int j = 0; j < i; ++j)
      if (values[i] && values[i] == values[j]) return true;
  return false;
}

inline std::string Label(int chord) {
  if (!chord) return {};
  std::string result;
#ifdef __APPLE__
  if (chord & kGlobe) result += "Globe+";
  if (chord & kCtrl) result += "Control+";
  if (chord & kAlt) result += "Option+";
  if (chord & kMeta) result += "Cmd+";
  if (chord & kShift) result += "Shift+";
#else
  if (chord & kCtrl) result += "Ctrl+";
  if (chord & kAlt) result += "Alt+";
  if (chord & kShift) result += "Shift+";
#ifdef _WIN32
  if (chord & kMeta) result += "Win+";
#else
  if (chord & kMeta) result += "Super+";
#endif
#endif
  const int key = chord & kKeyMask;
  if (FunctionKey(key)) return result + "F" + std::to_string(key - 0x70 + 1);
  if (key == 0x09) return result + "Tab";
#ifdef __APPLE__
  if (key == 0x0D) return result + "Return";
#else
  if (key == 0x0D) return result + "Enter";
#endif
  if (key == 0x1B) return result + "Esc";
  if (key == 0x20) return result + "Space";
  return result + static_cast<char>(key);
}

}  // namespace crossdesk::shortcuts

#endif
