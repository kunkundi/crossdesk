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
    if (op == "preset" && !draft.SelectPreset(index)) return "{}";
    if (op == "key" && !draft.SelectKey(v.value("row", -1), index)) return "{}";
    if (op == "ime" && !draft.SetInputSource(index == 1)) return "{}";

    json out = {{"profile", profile.Encode()},
                {"preset", int(draft.Layout())},
                {"ime", draft.KeepInputSource()},
                {"typing", json::array()},
                {"shortcuts", json::array()}};
    for (int row = 0; row < 3; ++row) {
      out["sources"].push_back(draft.Name(draft.Sources()[row], local_mac));
      out["targets"].push_back(draft.Name(draft.Targets()[row], draft.remote_mac));
      out["selected"].push_back(draft.Selection(row));
    }
    auto code = [&](int vk) { return native_key ? native_key(vk) : vk; };
    for (const auto& rule : profile.rules) {
      // Native layouts may consume a printable key before it reaches the bridge.
      out["typing"].push_back((rule.from.modifiers << 16) | code(rule.from.key));
      for (int mod : KeyChord::kModifiers)
        if (rule.from.modifiers & KeyChord::Bit(mod)) out["typing"].push_back(code(mod));
      if (rule.StartsShortcut()) {
        out["shortcuts"].push_back(code(rule.from.key));
        if (native_key && rule.from.key == 0x12) out["shortcuts"].push_back(code(0xA5));
      }
    }
    return out.dump();
  } catch (const json::exception&) {
    return "{}";
  }
}

}  // namespace crossdesk::mobile_controller
