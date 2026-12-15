/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-05
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MODIFIER_MAPPING_H_
#define _MODIFIER_MAPPING_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace crossdesk {

// The three modifier groups that differ between macOS and Windows/Linux
// keyboards. Meta is Win/Super on Windows and Linux and Command on macOS;
// Alt is Option on macOS.
enum class ModifierKey : uint8_t { Control = 0, Alt = 1, Meta = 2 };

// Which remote modifier each local modifier group sends. Several local groups
// may send the same remote modifier.
struct ModifierMapping {
  ModifierKey control = ModifierKey::Control;
  ModifierKey alt = ModifierKey::Alt;
  ModifierKey meta = ModifierKey::Meta;

  // Presets in the order shown by the settings UI. Custom is any other mapping.
  enum Preset : int {
    kPresetByName = 0,
    kPresetSwapControlMeta = 1,  // Ctrl <-> Command, the default setting
    kPresetSwapAltMeta = 2,      // Keyboard position: ⌃⌥⌘ <-> Ctrl Win Alt
    kPresetCustom = 3,
  };
  static constexpr int kPresetCount = 3;
  static constexpr int kKeyCount = 3;

  static constexpr ModifierMapping FromPreset(int preset) {
    switch (preset) {
      case kPresetSwapControlMeta:
        return {ModifierKey::Meta, ModifierKey::Alt, ModifierKey::Control};
      case kPresetSwapAltMeta:
        return {ModifierKey::Control, ModifierKey::Meta, ModifierKey::Alt};
      default:
        return {};
    }
  }

  constexpr int Preset() const {
    for (int preset = 0; preset < kPresetCount; ++preset)
      if (FromPreset(preset) == *this) return preset;
    return kPresetCustom;
  }

  constexpr bool IsIdentity() const { return *this == ModifierMapping{}; }

  constexpr ModifierKey Target(ModifierKey local) const {
    switch (local) {
      case ModifierKey::Control:
        return control;
      case ModifierKey::Alt:
        return alt;
      default:
        return meta;
    }
  }

  // Whether any held local group sends the remote modifier.
  constexpr bool Sends(ModifierKey remote, bool control_held, bool alt_held,
                       bool meta_held) const {
    return (control_held && control == remote) || (alt_held && alt == remote) ||
           (meta_held && meta == remote);
  }

  // A local group that sends the remote modifier, preferring the same key.
  constexpr std::optional<ModifierKey> LocalFor(ModifierKey remote) const {
    if (Target(remote) == remote) return remote;
    for (int index = 0; index < kKeyCount; ++index) {
      const auto local = static_cast<ModifierKey>(index);
      if (Target(local) == remote) return local;
    }
    return std::nullopt;
  }

  constexpr bool operator==(const ModifierMapping& other) const {
    return control == other.control && alt == other.alt && meta == other.meta;
  }
  constexpr bool operator!=(const ModifierMapping& other) const {
    return !(*this == other);
  }

  // Index form used by the settings UI: 0 = Ctrl, 1 = Alt, 2 = Win/Command.
  static constexpr std::optional<ModifierKey> KeyFromIndex(int index) {
    if (index < 0 || index >= kKeyCount) return std::nullopt;
    return static_cast<ModifierKey>(index);
  }
  static constexpr int KeyIndex(ModifierKey key) {
    return static_cast<int>(key);
  }

  // Compact form for lock-free storage.
  constexpr uint32_t Pack() const {
    return static_cast<uint32_t>(control) |
           (static_cast<uint32_t>(alt) << 2) |
           (static_cast<uint32_t>(meta) << 4);
  }
  static constexpr ModifierMapping Unpack(uint32_t packed) {
    const auto key = [](uint32_t value) {
      return value < kKeyCount ? static_cast<ModifierKey>(value)
                               : ModifierKey::Control;
    };
    return {key(packed & 3), key((packed >> 2) & 3), key((packed >> 4) & 3)};
  }

  // config.ini form: "control=meta,alt=alt,meta=control".
  std::string ToString() const {
    return std::string("control=") + KeyName(control) + ",alt=" +
           KeyName(alt) + ",meta=" + KeyName(meta);
  }

  static std::optional<ModifierMapping> Parse(std::string_view text) {
    ModifierMapping mapping;
    unsigned seen = 0;
    while (!text.empty()) {
      const auto comma = text.find(',');
      const auto item = Trim(text.substr(0, comma));
      text = comma == std::string_view::npos ? std::string_view{}
                                             : text.substr(comma + 1);
      if (item.empty()) continue;
      const auto equals = item.find('=');
      if (equals == std::string_view::npos) return std::nullopt;
      const auto local = KeyFromName(Trim(item.substr(0, equals)));
      const auto remote = KeyFromName(Trim(item.substr(equals + 1)));
      if (!local || !remote) return std::nullopt;
      const unsigned bit = 1u << KeyIndex(*local);
      if (seen & bit) return std::nullopt;
      seen |= bit;
      switch (*local) {
        case ModifierKey::Control:
          mapping.control = *remote;
          break;
        case ModifierKey::Alt:
          mapping.alt = *remote;
          break;
        case ModifierKey::Meta:
          mapping.meta = *remote;
          break;
      }
    }
    if (seen == 0) return std::nullopt;
    return mapping;
  }

 private:
  static const char* KeyName(ModifierKey key) {
    switch (key) {
      case ModifierKey::Control:
        return "control";
      case ModifierKey::Alt:
        return "alt";
      default:
        return "meta";
    }
  }

  static std::optional<ModifierKey> KeyFromName(std::string_view name) {
    if (name == "control" || name == "ctrl") return ModifierKey::Control;
    if (name == "alt" || name == "option") return ModifierKey::Alt;
    if (name == "meta" || name == "win" || name == "super" ||
        name == "command" || name == "cmd")
      return ModifierKey::Meta;
    return std::nullopt;
  }

  static std::string_view Trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
      text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
      text.remove_suffix(1);
    return text;
  }
};

}  // namespace crossdesk

#endif
