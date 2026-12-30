/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-17
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _KEYBOARD_MAPPER_H_
#define _KEYBOARD_MAPPER_H_

#include <remote_action.h>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace crossdesk {

// All platforms use wire VKs. A rule matches a physical key and an exact set
// of modifier families. Side and scan information survive unmapped presses.
struct KeyChord {
  int key = 0;
  unsigned modifiers = 0;
  // Win and left Win share a VK. An explicit side distinguishes a physical
  // override from the existing mapping for the whole modifier family.
  bool sided = false;
  static constexpr int kModifiers[] = {0x11, 0x10, 0x12, 0x5B};
  static constexpr std::pair<int, std::string_view> kSides[] = {
      {0xA2, "LCtrl"}, {0xA3, "RCtrl"}, {0xA4, "LAlt"}, {0xA5, "RAlt"},
      {0xA0, "LShift"}, {0xA1, "RShift"}, {0x5B, "LWin"}, {0x5C, "RWin"}};

  static int Family(size_t value) {
    if (value > 0xFF) return 0;
    const int vk = static_cast<int>(value);
    if (vk >= 0xA0 && vk <= 0xA5) return 0x10 + (vk - 0xA0) / 2;
    return vk == 0x5C ? 0x5B : vk;
  }
  static unsigned Bit(size_t vk) {
    for (unsigned i = 0; i < 4; ++i)
      if (Family(vk) == kModifiers[i]) return 1u << i;
    return 0;
  }
  bool operator==(const KeyChord& other) const {
    return key == other.key && modifiers == other.modifiers && sided == other.sided;
  }

  static const std::vector<std::pair<int, std::string>>& Keys() {
    static const auto keys = [] {
      std::vector<std::pair<int, std::string>> list = {{17, "Ctrl"},
                                                       {16, "Shift"},
                                                       {18, "Alt"},
                                                       {91, "Win"},
                                                       {32, "Space"},
                                                       {9, "Tab"},
                                                       {13, "Enter"},
                                                       {27, "Esc"},
                                                       {8, "Backspace"},
                                                       {46, "Delete"},
                                                       {20, "CapsLock"},
                                                       {45, "Insert"},
                                                       {36, "Home"},
                                                       {35, "End"},
                                                       {33, "PageUp"},
                                                       {34, "PageDown"},
                                                       {37, "Left"},
                                                       {38, "Up"},
                                                       {39, "Right"},
                                                       {40, "Down"},
                                                       {44, "PrintScreen"},
                                                       {19, "Pause"},
                                                       {145, "ScrollLock"},
                                                       {144, "NumLock"},
                                                       {93, "Menu"},
                                                       {0xBA, "Semicolon"},
                                                       {0xBB, "Equal"},
                                                       {0xBC, "Comma"},
                                                       {0xBD, "Minus"},
                                                       {0xBE, "Period"},
                                                       {0xBF, "Slash"},
                                                       {0xC0, "Backtick"},
                                                       {0xDB, "BracketLeft"},
                                                       {0xDC, "Backslash"},
                                                       {0xDD, "BracketRight"},
                                                       {0xDE, "Quote"},
                                                       {106, "NumMultiply"},
                                                       {107, "NumAdd"},
                                                       {109, "NumSubtract"},
                                                       {110, "NumDecimal"},
                                                       {111, "NumDivide"}};
      for (int i = 0; i < 26; ++i) list.emplace_back('A' + i, std::string(1, 'A' + i));
      for (int i = 0; i < 10; ++i) list.emplace_back('0' + i, std::to_string(i));
      for (int i = 1; i <= 24; ++i) list.emplace_back(111 + i, "F" + std::to_string(i));
      for (int i = 0; i < 10; ++i) list.emplace_back(96 + i, "Num" + std::to_string(i));
      return list;
    }();
    return keys;
  }

  static std::string Name(int vk, bool mac = false) {
    if (mac && Family(vk) == 91) return "Cmd";
    if (mac && Family(vk) == 18) return "Option";
    for (const auto& [code, label] : Keys())
      if (code == Family(vk)) return label;
    return {};
  }

  std::string Label(bool mac = false) const {
    if (!key) return "Off";
    if (sided) {
      for (auto [vk, token] : kSides)
        if (key == vk) return std::string(token);
    }
    std::string result;
    for (int mod : kModifiers)
      if (modifiers & Bit(mod)) result += Name(mod, mac) + "+";
    return result + Name(key, mac);
  }

  static bool Parse(std::string_view text, KeyChord& result) {
    result = {};
    while (!text.empty()) {
      const auto split = text.find('+');
      std::string token;
      for (char c : text.substr(0, split)) {
        if (c == ' ' || c == '\t' || c == '\r') continue;
        token += c >= 'a' && c <= 'z' ? c - 32 : c;
      }
      if (token == "CMD" || token == "COMMAND" || token == "SUPER") token = "WIN";
      if (token == "CONTROL") token = "CTRL";
      if (token == "OPTION") token = "ALT";
      if (token == "OFF" && !result.modifiers && split == text.npos) return true;
      int code = 0;
      for (const auto& [vk, name] : Keys()) {
        if (name.size() == token.size() &&
            std::equal(name.begin(), name.end(), token.begin(),
                       [](char a, char b) { return (a >= 'a' && a <= 'z' ? a - 32 : a) == b; })) {
          code = vk;
          break;
        }
      }
      if (!code) return false;
      if (split == text.npos) {
        result.key = code;
        return !result.modifiers || !Bit(code);
      }
      if (!Bit(code) || (result.modifiers & Bit(code))) return false;
      result.modifiers |= Bit(code);
      text.remove_prefix(split + 1);
    }
    return false;
  }
};

struct KeyboardProfile {
  struct Rule {
    KeyChord from, to;
    bool enabled = true;

    // A changed modifier can affect the character produced by the local
    // layout. Forward the next key as a physical press in that case.
    bool StartsShortcut() const {
      if (from.sided) return true;
      if (from.key == 0x12) return to.key != 0x12;
      return !KeyChord::Bit(from.key) && (KeyChord::Bit(to.key) || to.modifiers);
    }
  };
  static constexpr size_t kLimit = 64;
  std::vector<Rule> rules;
  // -1 follows the controller's existing Ctrl/Command preference.
  int swap = -1;

  const Rule* Find(KeyChord chord, bool include_disabled = false) const {
    for (const auto& rule : rules)
      if (rule.from == chord && (include_disabled || rule.enabled)) return &rule;
    return nullptr;
  }

  // One human-readable binding per line, with a separate optional base policy.
  std::string Encode() const {
    std::string out = swap == 1 ? "@swap" : swap == 0 ? "@plain" : "";
    for (const auto& rule : rules) {
      if (!out.empty()) out += '\n';
      if (!rule.enabled) out += '!';
      out += rule.from.Label() + "=" + rule.to.Label();
    }
    return out;
  }
  bool Decode(std::string_view text) {
    if (text.size() > 8192) return false;
    KeyboardProfile next;
    while (!text.empty()) {
      auto end = text.find('\n');
      auto line = text.substr(0, end);
      text.remove_prefix(end == text.npos ? text.size() : end + 1);
      if (line.empty()) continue;
      if ((line == "@swap" || line == "@plain") && next.rules.empty() && next.swap < 0) {
        next.swap = line == "@swap";
        continue;
      }
      // The retired input-source toggle saved this exception with an explicit base policy.
      if (next.swap >= 0 && line == "Ctrl+Space=Ctrl+Space") continue;
      Rule rule;
      if (line.front() == '!') {
        rule.enabled = false;
        line.remove_prefix(1);
      }
      const auto split = line.find('=');
      const auto source = line.substr(0, split);
      for (auto [vk, token] : KeyChord::kSides)
        if (source == token) rule.from = {vk, 0, true};
      if (next.rules.size() >= kLimit || split == line.npos ||
          (!rule.from.sided && !KeyChord::Parse(source, rule.from)) || !rule.from.key ||
          !KeyChord::Parse(line.substr(split + 1), rule.to) || next.Find(rule.from, true))
        return false;
      next.rules.push_back(rule);
    }
    *this = std::move(next);
    return true;
  }
};

// The three layout rows affect whole modifier families. Extra single-key
// overrides are independent of the layout and leave saved chords intact.
struct KeyboardMappingDraft {
  using Keys = std::array<int, 3>;
  enum Preset { Original, Shortcuts, Physical, Custom };
  static constexpr Keys kPC{17, 91, 18};
  static constexpr Keys kMac{17, 18, 91};

  struct Replacement {
    int source, target;
    bool enabled;
    size_t rule;
  };

  static const std::vector<KeyChord>& ReplacementSources() {
    static const auto keys = [] {
      std::vector<KeyChord> result{{20}};
      for (auto side : KeyChord::kSides) result.push_back({side.first, 0, true});
      for (int vk : {27, 9, 13, 32, 8, 46, 45, 36, 35, 33, 34, 37, 38, 39, 40, 44, 19, 145, 144})
        result.push_back({vk});
      for (int vk = 112; vk <= 123; ++vk) result.push_back({vk});
      for (const auto& [vk, name] : KeyChord::Keys()) {
        if (KeyChord::Bit(vk) || vk == 93 || (vk >= 124 && vk <= 135)) continue;
        if (std::find(result.begin(), result.end(), KeyChord{vk}) == result.end()) result.push_back({vk});
      }
      return result;
    }();
    return keys;
  }

  static const std::vector<int>& ReplacementTargets() {
    static const auto keys = [] {
      std::vector<int> result{91, 17, 18, 16};
      for (const auto& source : ReplacementSources())
        if (!source.sided) result.push_back(source.key);
      return result;
    }();
    return keys;
  }

  std::vector<Replacement> Replacements() const {
    std::vector<Replacement> result;
    const auto& sources = ReplacementSources();
    const auto& targets = ReplacementTargets();
    for (size_t i = 0; i < profile.rules.size(); ++i) {
      const auto& rule = profile.rules[i];
      if (rule.to.modifiers) continue;
      auto from = std::find(sources.begin(), sources.end(), rule.from);
      auto to = std::find(targets.begin(), targets.end(), rule.to.key);
      if (from != sources.end() && to != targets.end())
        result.push_back({int(from - sources.begin()), int(to - targets.begin()), rule.enabled, i});
    }
    return result;
  }

  bool EditReplacement(std::string_view op, int row, int index) {
    auto& rules = profile.rules;
    const auto& sources = ReplacementSources();
    const auto& targets = ReplacementTargets();
    if (op == "add") {
      if (rules.size() >= KeyboardProfile::kLimit) return false;
      for (auto source : sources) {
        if (profile.Find(source, true)) continue;
        const int target = KeyChord::Family(source.key) == 91 ? 17 : 91;
        rules.insert(rules.begin(), KeyboardProfile::Rule{source, {target}});
        return true;
      }
      return false;
    }
    const auto rows = Replacements();
    if (row < 0 || size_t(row) >= rows.size()) return false;
    const auto i = rows[row].rule;
    auto& rule = rules[i];
    if (op == "remove") {
      rules.erase(rules.begin() + i);
    } else if (op == "toggle") {
      rule.enabled = !rule.enabled;
    } else if (op == "source" && index >= 0 && size_t(index) < sources.size()) {
      auto other = profile.Find(sources[index], true);
      if (other && other != &rule) return false;
      rule.from = sources[index];
    } else if (op == "target" && index >= 0 && size_t(index) < targets.size()) {
      rule.to = {targets[index]};
    } else {
      return false;
    }
    return true;
  }

  KeyboardProfile profile;
  bool local_mac = false;
  bool remote_mac = false;
  bool default_swap = false;

  Keys Sources() const { return local_mac ? kMac : kPC; }
  Keys Targets() const { return remote_mac ? kMac : kPC; }
  static std::string Name(int key, bool mac) {
    if (mac && key == 17) return "Control";
    if (mac && key == 91) return "Command";
    // Profile tokens stay stable even when the keycap label has spaces.
    switch (key) {
      case 20: return "Caps Lock";
      case 33: return "Page Up";
      case 34: return "Page Down";
      case 44: return "Print Screen";
      case 144: return "Num Lock";
      case 145: return "Scroll Lock";
    }
    return KeyChord::Name(key, mac);
  }
  static std::string SourceName(KeyChord key, bool mac, bool linux_host,
                                const std::string& left, const std::string& right) {
    const int vk = KeyChord::Family(key.key);
    const auto label = linux_host && vk == 91 ? "Super" : Name(vk, mac);
    if (!key.sided) return label;
    const bool right_side = vk == 0x5B ? key.key == 0x5C : key.key % 2 != 0;
    auto text = right_side ? right : left;
    const auto at = text.find("{0}");
    return at == text.npos ? label : text.replace(at, 3, label);
  }
  bool Swapped() const { return profile.swap < 0 ? default_swap : profile.swap != 0; }
  static int Swap(int key) { return key == 17 ? 91 : key == 91 ? 17 : key; }
  int Target(int row) const {
    int key = Sources()[row];
    if (const auto* rule = profile.Find({key, 0}))
      return rule->to.modifiers ? 0 : rule->to.key;
    return Swapped() ? Swap(key) : key;
  }
  int Selection(int row) const {
    const auto keys = Targets();
    return int(std::find(keys.begin(), keys.end(), Target(row)) - keys.begin());
  }
  Preset Layout() const {
    const Keys mapped{Target(0), Target(1), Target(2)};
    if (mapped == Sources()) return Original;
    if (local_mac != remote_mac) {
      if (mapped == Targets()) return Physical;
      if (mapped == Keys{Swap(Sources()[0]), Swap(Sources()[1]), Swap(Sources()[2])})
        return Shortcuts;
    }
    return Custom;
  }

  bool SelectPreset(int preset) {
    if (preset < Original || preset > Physical || (preset != Original && local_mac == remote_mac))
      return false;
    const auto original = profile;
    profile.swap = preset == Shortcuts;
    for (int row = 0; row < 3; ++row) Remove({Sources()[row], 0});
    if (preset == Physical) {
      for (int row = 0; row < 3; ++row) {
        if (!SelectKey(row, row)) {
          profile = original;
          return false;
        }
      }
    }
    return true;
  }
  bool SelectKey(int row, int index) {
    if (row < 0 || row >= 3 || index < 0 || index >= 3) return false;
    int key = Sources()[row];
    int target = Targets()[index];
    return Set({key, 0}, {target, 0}, target != (Swapped() ? Swap(key) : key));
  }

 private:
  void Remove(KeyChord from) {
    auto& rules = profile.rules;
    auto it = std::find_if(rules.begin(), rules.end(), [&](const auto& r) { return r.from == from; });
    if (it != rules.end()) rules.erase(it);
  }
  bool Set(KeyChord from, KeyChord to, bool needed) {
    Remove(from);
    if (needed && profile.rules.size() >= KeyboardProfile::kLimit) return false;
    if (needed) profile.rules.push_back({from, to});
    profile.swap = Swapped();
    return true;
  }
};

class KeyboardMapper {
 public:
  using Key = KeyboardStateKey;
  using Keys = std::vector<Key>;
  struct Edge {
    Key key;
    bool down;
  };
  const Keys& Held() const { return held_; }
  bool Empty() const { return presses_.empty(); }

  // Freeze the profile for the entire physical chord. The target of a rule
  // never passes through the mapper again, including the built-in swap.
  std::vector<Edge> Apply(Key input, bool down, const KeyboardProfile& profile, bool swap) {
    auto press = std::find_if(presses_.begin(), presses_.end(),
                              [&](const auto& p) { return Same(p.input, input); });
    if (!down) {
      if (press == presses_.end()) return {};
      presses_.erase(press);
    } else if (press != presses_.end()) {
      if (!press->output.key_value || KeyChord::Bit(press->output.key_value) ||
          !Contains(held_, press->output))
        return {};
      return {{press->output, true}};
    } else {
      if (Empty()) {
        profile_ = profile;
        swap_ = profile.swap < 0 ? swap : profile.swap != 0;
      }
      const int vk = KeyChord::Family(input.key_value);
      unsigned mods = 0;
      for (const auto& p : presses_) mods |= KeyChord::Bit(p.input.key_value);
      auto* rule = mods ? profile_.Find({vk, mods}) : nullptr;
      if (!rule && KeyChord::Bit(vk)) rule = profile_.Find({int(input.key_value), 0, true});
      if (!rule) rule = profile_.Find({vk, 0});
      Press next{input, input};
      if (rule) {
        next.output = Output(rule->to.key);
        next.add = rule->to.modifiers;
        next.consume = rule->to.key ? rule->from.modifiers : 0;
      } else if (swap_) {
        if (vk == 17) next.output = Output(input.key_value == 0xA3 ? 0x5C : 0x5B);
        if (vk == 91) next.output = Output(input.key_value == 0x5C ? 0xA3 : 0xA2);
      }
      presses_.push_back(next);
    }
    return Update();
  }

  // A heartbeat repairs a missed edge. Never re-interpret an existing press
  // from the (unordered) snapshot, even after its original modifiers went up.
  void Reconcile(KeyboardState& state, const KeyboardProfile& profile, bool swap) {
    const auto count = (std::min)(state.pressed_count, kMaxKeyboardStateKeys);
    const Keys raw(state.pressed_keys, state.pressed_keys + count);
    for (auto it = presses_.begin(); it != presses_.end();) {
      if (!Contains(raw, it->input))
        it = presses_.erase(it);
      else
        ++it;
    }
    Update();
    for (bool modifier : {true, false}) {
      for (const auto& key : raw) {
        if (!!KeyChord::Bit(key.key_value) != modifier) continue;
        if (std::none_of(presses_.begin(), presses_.end(),
                         [&](const Press& p) { return Same(key, p.input); }))
          Apply(key, true, profile, swap);
      }
    }
    state.pressed_count = (std::min)(held_.size(), kMaxKeyboardStateKeys);
    std::copy_n(held_.begin(), state.pressed_count, state.pressed_keys);
  }

 private:
  struct Press {
    Key input, output;
    unsigned add = 0, consume = 0;
  };
  static bool Same(Key a, Key b) {
    return a.key_value == b.key_value && (a.key_value != 13 || a.extended == b.extended);
  }
  static bool Contains(const Keys& keys, Key key) {
    return std::any_of(keys.begin(), keys.end(), [&](Key k) { return Same(k, key); });
  }
  static Key Output(int vk) {
    switch (vk) {
      case 0x11:
      case 0xA2:
        return {0xA2, 0x1D, false};
      case 0xA3:
        return {0xA3, 0x1D, true};
      case 0x10:
        return {0xA0, 0x2A, false};
      case 0x12:
        return {0xA4, 0x38, false};
      case 0x5B:
      case 0x5C:
        return {size_t(vk), uint32_t(vk), true};
      default:
        return {size_t(vk), 0, (vk >= 33 && vk <= 46) || vk == 111};
    }
  }
  std::vector<Edge> Update() {
    unsigned consumed = 0;
    for (const auto& p : presses_) consumed |= p.consume;
    Keys desired;
    auto add = [&](Key key) {
      if (key.key_value && !Contains(desired, key)) desired.push_back(key);
    };
    for (const auto& p : presses_) {
      if (consumed & KeyChord::Bit(p.input.key_value)) continue;
      for (int mod : KeyChord::kModifiers)
        if (p.add & KeyChord::Bit(mod)) add(Output(mod));
      add(p.output);
    }
    // Multiple sources may own the same output. Only send transitions at
    // ownership boundaries, releasing the old modifiers before new ones.
    std::vector<Edge> edges;
    for (bool modifier : {false, true})
      for (auto it = held_.rbegin(); it != held_.rend(); ++it)
        if (!!KeyChord::Bit(it->key_value) == modifier && !Contains(desired, *it))
          edges.push_back({*it, false});
    for (bool modifier : {true, false})
      for (const auto& key : desired)
        if (!!KeyChord::Bit(key.key_value) == modifier && !Contains(held_, key))
          edges.push_back({key, true});
    held_ = std::move(desired);
    return edges;
  }
  KeyboardProfile profile_;
  std::vector<Press> presses_;
  Keys held_;
  bool swap_ = false;
};

}  // namespace crossdesk

#endif
