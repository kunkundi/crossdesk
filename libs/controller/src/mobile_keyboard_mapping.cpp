#include "mobile_keyboard_mapping.h"

#include <nlohmann/json.hpp>

namespace crossdesk::mobile_controller {

std::string UpdateKeyboardMapping(const std::string& request, bool local_mac,
                                  int (*native_key)(int)) {
  using json = nlohmann::json;
  if (request.size() > 16384) return "{}";
  try {
    const auto v = json::parse(request);
    KeyboardMappingDraft draft;
    draft.local_mac = local_mac;
    draft.remote_mac = v.value("mac", false);
    draft.default_swap = v.value("swap", false);
    auto& profile = draft.profile;
    if (!profile.Decode(v.value("profile", ""))) return "{}";
    const auto op = v.value("op", "");
    const auto index = v.value("index", -1);
    const auto row = v.value("row", -1);
    if (op == "preset") {
      if (!draft.SelectPreset(index)) return "{}";
    } else if (op == "key") {
      if (!draft.SelectKey(row, index)) return "{}";
    } else if (!op.empty() && op != "load" && !draft.EditReplacement(op, row, index)) {
      return "{}";
    }

    json out = {{"profile", profile.Encode()},
                {"preset", int(draft.Layout())},
                {"canAdd", profile.rules.size() < KeyboardProfile::kLimit},
                {"rules", json::array()},
                {"typing", json::array()},
                {"shortcuts", json::array()}};
    for (int row = 0; row < 3; ++row) {
      out["sources"].push_back(draft.Name(draft.Sources()[row], local_mac));
      out["targets"].push_back(draft.Name(draft.Targets()[row], draft.remote_mac));
      out["selected"].push_back(draft.Selection(row));
    }
    const auto left = v.value("left", "Left {0}");
    const auto right = v.value("right", "Right {0}");
    for (auto key : draft.ReplacementSources())
      out["fromKeys"].push_back(draft.SourceName(key, local_mac, false, left, right));
    for (int key : draft.ReplacementTargets())
      out["toKeys"].push_back(draft.Name(key, draft.remote_mac));
    for (const auto& rule : draft.Replacements())
      out["rules"].push_back({{"source", rule.source}, {"target", rule.target}, {"enabled", rule.enabled}});
    auto code = [&](int vk) { return native_key ? native_key(vk) : vk; };
    for (const auto& rule : profile.rules) {
      if (!rule.enabled) continue;
      // Native layouts may consume a printable key before it reaches the bridge.
      auto include = [&](int key) {
        out["typing"].push_back((rule.from.modifiers << 16) | code(key));
        if (rule.StartsShortcut()) out["shortcuts"].push_back(code(key));
      };
      include(rule.from.key);
      if (!rule.from.sided && KeyChord::Bit(rule.from.key)) {
        for (auto side : KeyChord::kSides)
          if (KeyChord::Family(side.first) == rule.from.key) include(side.first);
      }
      for (int mod : KeyChord::kModifiers)
        if (rule.from.modifiers & KeyChord::Bit(mod)) out["typing"].push_back(code(mod));
    }
    return out.dump();
  } catch (const json::exception&) {
    return "{}";
  }
}

}  // namespace crossdesk::mobile_controller
