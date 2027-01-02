#include <remote_action.h>
#include <remote_action_json.h>
#include <remote_display_catalog.h>
#include <set>
#include <display_resolution_preferences.h>

#include <algorithm>
#include <charconv>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include <nlohmann/json.hpp>

namespace crossdesk {
namespace {

using json = nlohmann::json;

json DisplayResolutionsJson(const std::vector<DisplayResolutionInfo>& displays) {
  json result = json::array();
  for (const auto& display : displays) {
    json modes = json::array();
    for (const auto& mode : display.modes)
      modes.push_back({{"width", mode.width}, {"height", mode.height}});
    auto value = DisplayResolutionPreferenceJson({display.display_key, display.current, display.pixel_size});
    if (!display.preference_key.empty()) value["preference_key"] = display.preference_key;
    value["display_id"] = display.display_id;
    if (display.independent_resize) value["independent_resize"] = true;
    if (display.supports_virtual_follow) value["supports_virtual_follow"] = true;
    if (display.virtual_follow) value["virtual_follow"] = true;
    switch (display.viewport_follow) {
      case ViewportFollow::modes: value["viewport_follow"] = "modes"; break;
      case ViewportFollow::pixel_modes: value["viewport_follow"] = "pixel_modes"; break;
      case ViewportFollow::headless: value["viewport_follow"] = "headless"; break;
      case ViewportFollow::isolate_exact:
        // Old controllers can still isolate on an aspect mismatch.
        value["viewport_exact"] = true;
        [[fallthrough]];
      case ViewportFollow::isolate: value["viewport_follow"] = "isolate"; break;
      case ViewportFollow::none: break;
    }
    if (display.viewport_limit)
      value["viewport_limit"] = {{"width", display.viewport_limit->width},
                                 {"height", display.viewport_limit->height}};
    if (display.desktop_scale != 1.0f && ValidDesktopScale(display.desktop_scale))
      value["desktop_scale"] = display.desktop_scale;
    if (!display.scale_percentages.empty()) {
      value["scale_percentages"] = display.scale_percentages;
      if (display.scale_percent) value["scale_percent"] = display.scale_percent;
    }
    value["modes"] = std::move(modes);
    result.push_back(std::move(value));
  }
  return result;
}

bool ReadInteger(const json& object, const char* key, int64_t min,
                 int64_t max, int64_t& result) {
  const auto& value = object.at(key);
  if (!value.is_number_integer() ||
      (value.is_number_unsigned() && value.get<uint64_t>() > uint64_t(max)))
    return false;
  result = value.get<int64_t>();
  return result >= min && result <= max;
}

bool ReadCursorImageId(const json& value, uint64_t& id) {
  if (value.is_number_unsigned()) {
    id = value.get<uint64_t>();
    return true;
  }
  if (!value.is_string()) return false;
  const auto& text = value.get_ref<const std::string&>();
  const auto end = text.data() + text.size();
  const auto parsed = std::from_chars(text.data(), end, id);
  return parsed.ec == std::errc{} && parsed.ptr == end;
}

bool ValidCursorImage(const CursorImage& image) {
  return image.image_id != 0 && image.width > 0 && image.height > 0 &&
         image.width <= kMaxCursorImageEdge && image.height <= kMaxCursorImageEdge &&
         std::isfinite(image.scale_factor) && image.scale_factor > 0 &&
         !image.data.empty() && image.data.size() <= kMaxCursorImageBase64;
}

bool ReadMouseDelta(const json& mouse, const char* key, float& delta) {
  const auto value = mouse.find(key);
  if (value == mouse.end()) {
    delta = 0.f;
    return true;
  }
  if (!value->is_number()) return false;
  delta = value->get<float>();
  return std::isfinite(delta);
}

bool ReadDisplayKey(const json& object, int& id, std::string& key) {
  int64_t index = 0;
  if (!ReadInteger(object, "display_id", 0, kMaxResolutionDisplays - 1, index))
    return false;
  key = object.at("display_key").get<std::string>();
  if (key.empty() || key.size() > 1024 || key.find('\0') != std::string::npos)
    return false;
  id = int(index);
  return true;
}

}  // namespace

bool ReadDisplayResolutions(const json& values,
                            std::vector<DisplayResolutionInfo>& result) {
  result.clear();
  if (!values.is_array() || values.size() > kMaxResolutionDisplays) return false;
  for (const auto& value : values) {
    DisplayResolutionInfo display;
    if (!ReadDisplayKey(value, display.display_id, display.display_key) ||
        !ReadResolution(value, display.current) ||
        !ReadDisplayPixelSize(value, display.pixel_size)) return false;
    if (const auto key = value.find("preference_key"); key != value.end()) {
      if (!key->is_string()) return false;
      display.preference_key = key->get<std::string>();
      if (display.preference_key.size() > 1024 ||
          !MatchesDisplayPreference(display.display_key, display.preference_key)) return false;
    }
    display.independent_resize = value.value("independent_resize", json{}) == true;
    display.supports_virtual_follow = value.value("supports_virtual_follow", json{}) == true;
    display.virtual_follow = value.value("virtual_follow", json{}) == true;
    const auto viewport = value.value("viewport_follow", json{});
    if (viewport == "modes") display.viewport_follow = ViewportFollow::modes;
    if (viewport == "pixel_modes") display.viewport_follow = ViewportFollow::pixel_modes;
    if (viewport == "headless") display.viewport_follow = ViewportFollow::headless;
    if (viewport == "isolate")
      display.viewport_follow = value.value("viewport_exact", json{}) == true
          ? ViewportFollow::isolate_exact : ViewportFollow::isolate;
    if (const auto limit = value.find("viewport_limit"); limit != value.end()) {
      DisplayResolution size;
      if (display.viewport_follow != ViewportFollow::headless ||
          !ReadResolution(*limit, size) || !ValidVirtualFollowResolution(size)) return false;
      display.viewport_limit = size;
    }
    if (const auto scale = value.find("desktop_scale");
        scale != value.end() && scale->is_number() && ValidDesktopScale(scale->get<double>()))
      display.desktop_scale = scale->get<float>();
    if (const auto options = value.find("scale_percentages"); options != value.end()) {
      if (!options->is_array() || options->size() > kMaxDisplayScaleOptions) return false;
      if (value.contains("scale_percent")) {
        int64_t percent;
        if (!ReadInteger(value, "scale_percent", 100, 500, percent)) return false;
        display.scale_percent = int(percent);
      }
      for (const auto& percent : *options) {
        if (!percent.is_number_integer() || percent < 100 || percent > 500 ||
            (!display.scale_percentages.empty() && percent <= display.scale_percentages.back()))
          return false;
        display.scale_percentages.push_back(percent.get<int>());
      }
      if (!display.SupportsScale(display.ScalePercent())) display.scale_percentages.clear();
    }
    if (std::any_of(result.begin(), result.end(), [&](const auto& existing) {
          return existing.display_id == display.display_id;
        })) return false;
    const auto& modes = value.at("modes");
    if (!modes.is_array() || modes.size() > kMaxDisplayResolutionModes) return false;
    for (const auto& mode : modes) {
      DisplayResolution parsed;
      if (!ReadResolution(mode, parsed)) return false;
      if (std::find(display.modes.begin(), display.modes.end(), parsed) ==
          display.modes.end()) display.modes.push_back(parsed);
    }
    result.push_back(std::move(display));
  }
  return true;
}

namespace {

void ResetHostInfo(HostInfo& info) {
  info.host_name[0] = '\0';
  info.host_name_size = 0;
  info.app_version[0] = '\0';
  info.platform = HostPlatform::Unknown;
  info.display_list = nullptr;
  info.display_num = 0;
  info.left = nullptr;
  info.top = nullptr;
  info.right = nullptr;
  info.bottom = nullptr;
  info.supports_privacy_screen = false;
  info.supports_video_settings = false;
  info.supports_microphone = false;
  info.supports_high_frame_rate = false;
  info.supports_video_codec_status = false;
  info.supports_text_input = false;
  info.supports_text_focus = false;
  info.supports_native_touch = false;
  info.supports_native_pen = false;
  info.uses_wayland_pointer = false;
  info.wayland_share_ended = false;
  info.vdd_unavailable = false;
  info.supports_relative_mouse = false;
  info.supports_precise_wheel = false;
  info.supports_side_buttons = false;
  info.supports_display_windows = false;
  info.can_create_virtual_display = false;
  info.supports_display_input = false;
  info.supports_separate_display_cursor = false;
  info.display_windows_reported = false;
  info.supports_deskhub_preview = false;
  info.supports_deskhub_resolution = false;
  info.supports_deskhub_fps15 = false;
  info.supports_deskhub_bandwidth = false;
  info.supports_file_browser = false;
  info.file_resume_id[0] = '\0';
  info.supports_file_drag_out = false;
  info.supports_chunked_clipboard_text = false;
  info.supports_clipboard_write_ack = false;
  info.supports_file_clipboard = false;
  info.supports_clipboard_folders = false;
  info.supports_clipboard_images = false;
  info.supports_file_paste_request = false;
  info.file_clipboard_version = 0;
  info.supports_cursor_image = false;
}

void CopyHostName(HostInfo& info, const std::string& host_name) {
  std::size_t size = std::min(
      {host_name.size(), host_name.find('\0'), sizeof(info.host_name) - 1});
  // Keep the fixed-size UTF-8 field from ending inside a multibyte character.
  while (size > 0 && size < host_name.size() &&
         (static_cast<unsigned char>(host_name[size]) & 0xC0) == 0x80) {
    --size;
  }
  std::memcpy(info.host_name, host_name.data(), size);
  info.host_name[size] = '\0';
  info.host_name_size = size;
}

bool AllocateHostDisplays(HostInfo& info, std::size_t count) {
  if (count == 0) return true;

  info.display_list = static_cast<char**>(std::calloc(count, sizeof(char*)));
  info.left = static_cast<int*>(std::malloc(count * sizeof(int)));
  info.top = static_cast<int*>(std::malloc(count * sizeof(int)));
  info.right = static_cast<int*>(std::malloc(count * sizeof(int)));
  info.bottom = static_cast<int*>(std::malloc(count * sizeof(int)));
  return info.display_list && info.left && info.top && info.right &&
         info.bottom;
}

char* DuplicateString(const std::string& value) {
  char* copy = static_cast<char*>(std::malloc(value.size() + 1));
  if (copy == nullptr) return nullptr;
  std::memcpy(copy, value.data(), value.size());
  copy[value.size()] = '\0';
  return copy;
}

}  // namespace

bool ParseDisplayResolutionPreferences(
    const std::string& text, std::vector<DisplayResolutionPreference>& result) {
  return text.size() <= 65536 &&
      ReadDisplayResolutionPreferences(json::parse(text, nullptr, false), result);
}

const char* HostPlatformName(HostPlatform platform) {
  switch (platform) {
    case HostPlatform::Windows: return "windows";
    case HostPlatform::MacOS: return "macos";
    case HostPlatform::Linux: return "linux";
    case HostPlatform::IOS: return "ios";
    case HostPlatform::Android: return "android";
    case HostPlatform::HarmonyOS: return "harmonyos";
    default: return "unknown";
  }
}

HostPlatform ParseHostPlatform(const std::string& platform) {
  if (platform == "windows") return HostPlatform::Windows;
  if (platform == "macos") return HostPlatform::MacOS;
  if (platform == "linux") return HostPlatform::Linux;
  if (platform == "ios") return HostPlatform::IOS;
  if (platform == "android") return HostPlatform::Android;
  if (platform == "harmonyos") return HostPlatform::HarmonyOS;
  return HostPlatform::Unknown;
}

RemoteAction MakeHostInformation(const std::string& host_name,
                                 const std::vector<HostDisplay>& displays,
                                 bool supports_privacy_screen,
                                 const std::string& app_version,
                                 HostPlatform platform) {
  RemoteAction action{};
  action.type = ControlType::host_infomation;
  ResetHostInfo(action.i);

  const std::size_t count = displays.size();
  if (AllocateHostDisplays(action.i, count)) {
    action.i.display_num = count;
    for (std::size_t index = 0; index < count; ++index) {
      const HostDisplay& display = displays[index];
      action.i.display_list[index] = DuplicateString(display.name);
      action.i.left[index] = display.left;
      action.i.top[index] = display.top;
      action.i.right[index] = display.right;
      action.i.bottom[index] = display.bottom;
    }
  } else {
    FreeRemoteAction(action);
  }

  action.i.supports_privacy_screen = supports_privacy_screen;
  action.i.platform = platform;
  CopyHostName(action.i, host_name);
  // Never advertise a truncated version as a different, valid release.
  if (app_version.size() < sizeof(action.i.app_version) &&
      app_version.find('\0') == std::string::npos) {
    std::memcpy(action.i.app_version, app_version.c_str(), app_version.size() + 1);
  }
  return action;
}

std::string RemoteAction::to_json() const { return ToJson(*this); }

bool RemoteAction::from_json(const std::string& json_string) {
  RemoteAction temporary{};
  if (!FromJson(json_string, temporary)) return false;
  *this = temporary;
  return true;
}

namespace {
constexpr const char* kFocusStates[] = {"unknown", "editable", "not_editable", "secure"};

bool CanRequestTextFocus(const RemoteAction& action) {
  if (action.type == ControlType::mouse)
    return !action.m.relative && action.m.flag == MouseFlag::left_up;
  return action.type == ControlType::touch_frame && action.contacts.size() == 1 &&
         action.contacts.front().phase == TouchPhase::up;
}
}  // namespace

std::string RemoteAction::ToJson(const RemoteAction& action) {
  auto object = wire::ActionJson(action);
  return object.is_null() ? std::string{} : object.dump();
}

json wire::DisplayJson(const HostDisplay& bounds, const RemoteDisplayBinding* stream) {
  json item{{"name", bounds.name}, {"left", bounds.left}, {"top", bounds.top},
            {"right", bounds.right}, {"bottom", bounds.bottom}};
  if (!stream) return item;
  item["available"] = stream->binding != 0;
  if (stream->binding) {
    item["binding"] = stream->binding;
    item["stream_id"] = stream->stream_id;
  }
  return item;
}

void wire::SetHostDisplays(json& host, json displays, int active, uint64_t revision,
                           uint64_t epoch, uint64_t request, bool accepted) {
  if (active >= 0 && size_t(active) < displays.size()) host["active_display"] = active;
  else host.erase("active_display");
  host["display_num"] = displays.size();
  host["displays"] = std::move(displays);
  if (!revision) return;
  host["display_updates_version"] = 1;
  host["display_revision"] = revision;
  host["view_epoch"] = epoch;
  if (request)
    host["selection_result"] = {{"request_id", request}, {"accepted", accepted}};
}

json wire::ActionJson(const RemoteAction& action) {
  if (action.type == ControlType::invalid) return {};

  json object;
  object["type"] = action.type;
  if (action.focus_request && CanRequestTextFocus(action))
    object["focus_request"] = action.focus_request;
  switch (action.type) {
    case ControlType::text_focus: {
      const auto state = static_cast<unsigned>(action.focus_state);
      if (!action.focus_request || action.focus_display < 0 ||
          action.focus_display >= kMaxResolutionDisplays || state >= std::size(kFocusStates)) return {};
      object["text_focus"] = {{"request_id", action.focus_request}, {"display_id", action.focus_display},
                              {"state", kFocusStates[state]}};
      break;
    }
    case ControlType::touch_frame: {
      auto points = json::array();
      if (action.touch_display < 0 || action.contacts.size() > kMaxTouchContacts) return {};
      uint32_t used = 0;
      for (const auto& p : action.contacts) {
        if (p.id < 0 || p.id > 31 || (used & (1u << p.id)) ||
            p.phase < TouchPhase::down || p.phase > TouchPhase::cancel ||
            !std::isfinite(p.x) || !std::isfinite(p.y) ||
            p.x < 0 || p.x > 1 || p.y < 0 || p.y > 1) return {};
        used |= 1u << p.id;
        if (p.pen) {
          const auto& pen = *p.pen;
          if (action.contacts.size() != 1 || !std::isfinite(pen.pressure) ||
              pen.pressure < 0 || pen.pressure > 1 || pen.tilt_x < -90 || pen.tilt_x > 90 ||
              pen.tilt_y < -90 || pen.tilt_y > 90 || (pen.flags & ~(pen_barrel | pen_eraser))) return {};
          points.push_back({p.id, int(p.phase), p.x, p.y, pen.pressure, pen.tilt_x, pen.tilt_y, pen.flags});
        } else {
          points.push_back({p.id, int(p.phase), p.x, p.y});
        }
      }
      object["contacts"] = std::move(points);
      object["display"] = action.touch_display;
      break;
    }
    case ControlType::mouse:
      if (!ValidWheelSteps(action.m.s)) return {};
      object["mouse"] = {{"x", action.m.x},
                         {"y", action.m.y},
                         {"s", action.m.s},
                         {"flag", action.m.flag}};
      if (action.mouse_click_compatibility && !action.m.relative && action.m.flag == MouseFlag::left_up)
        object["mouse"]["compat_click"] = true;
      if ((action.m.flag == MouseFlag::wheel_vertical || action.m.flag == MouseFlag::wheel_horizontal)
          && action.m.wheel_delta != 0) {
        object["mouse"]["wheel_delta"] = action.m.wheel_delta;
      }
      if (action.m.relative) {
        object["mouse"]["relative"] = true;
        if (action.m.flag == MouseFlag::move) {
          object["mouse"]["dx"] = action.m.dx;
          object["mouse"]["dy"] = action.m.dy;
        }
      }
      if (action.mouse_display != -1) {
        if (action.m.relative || action.mouse_display < 0 ||
            action.mouse_display >= kMaxResolutionDisplays) return {};
        object["mouse"]["display"] = action.mouse_display;
      }
      if (action.pointer_sequence) object["mouse"]["seq"] = action.pointer_sequence;
      break;
    case ControlType::text_input:
      if (action.text.empty() || action.text.size() > kMaxTextInputBytes ||
          action.text.find('\0') != std::string::npos) return {};
      object["text"] = action.text;
      break;
    case ControlType::keyboard:
      object["keyboard"] = {{"key_value", action.k.key_value},
                            {"scan_code", action.k.scan_code},
                            {"extended", action.k.extended},
                            {"flag", action.k.flag}};
      if (action.k.key_value == 0x1b && action.drag_escape)
        object["keyboard"]["drag_escape"] = true;
      break;
    case ControlType::keyboard_state: {
      json keys = json::array();
      const std::size_t pressed_count =
          std::min(action.ks.pressed_count, kMaxKeyboardStateKeys);
      for (std::size_t index = 0; index < pressed_count; ++index) {
        keys.push_back(
            {{"key_value", action.ks.pressed_keys[index].key_value},
             {"scan_code", action.ks.pressed_keys[index].scan_code},
             {"extended", action.ks.pressed_keys[index].extended}});
      }
      auto& state = object["keyboard_state"];
      state = {{"seq", action.ks.seq}, {"pressed_keys", keys}};
      const auto& locks = action.keyboard_locks;
      if (locks.caps) state["caps_lock"] = *locks.caps;
      if (locks.num) state["num_lock"] = *locks.num;
      if (locks.scroll) state["scroll_lock"] = *locks.scroll;
      break;
    }
    case ControlType::cursor_state:
      object["cursor_state"] =
          {{"seq", action.cs.seq},
           {"visible", action.cs.visible},
           {"shape", static_cast<int>(action.cs.shape)},
           {"position_valid", action.cs.position_valid},
           {"x", action.cs.x},
           {"y", action.cs.y},
           {"visual_offset_x", action.cs.visual_offset_x},
           {"visual_offset_y", action.cs.visual_offset_y},
           {"display_id", action.cs.display_id},
           {"position_update", action.cs.position_update},
           {"render_mode", static_cast<int>(action.cs.render_mode)},
           {"hidden_reason", static_cast<int>(action.cs.hidden_reason)}};
      if (action.cs.image_id != 0)
        object["cursor_state"]["image_id"] = std::to_string(action.cs.image_id);
      break;
    case ControlType::cursor_image: {
      const auto& image = action.cursor_bitmap;
      if (!ValidCursorImage(image) || image.hotspot_x < 0 || image.hotspot_y < 0 ||
          image.hotspot_x > int32_t(image.width) || image.hotspot_y > int32_t(image.height))
        return {};
      object.update({{"image_id", std::to_string(image.image_id)},
                     {"width", image.width}, {"height", image.height},
                     {"hotspot_x", image.hotspot_x}, {"hotspot_y", image.hotspot_y},
                     {"scale_factor", image.scale_factor}, {"encoding", "png"},
                     {"data", image.data}});
      // Keep the PNG usable by peers with the original message size limit.
      if (!image.and_xor_mask.empty() &&
          image.and_xor_mask.size() <= kMaxCursorImageBase64 - image.data.size())
        object["and_xor_mask"] = image.and_xor_mask;
      break;
    }
    case ControlType::video_codec_status:
      object["video_codec"] = {{"encoder", action.vcs.encoder}};
      if (action.vcs.capture_method[0])
        object["video_codec"]["capture_method"] = action.vcs.capture_method;
      if (action.vcs.hevc_timeout_stream[0])
        object["video_codec"]["hevc_timeout_stream"] = action.vcs.hevc_timeout_stream;
      break;
    case ControlType::display_resolution:
    case ControlType::display_resolution_status: {
      const auto& change = action.resolution_change;
      if (change.request_id == 0 ||
          change.display_id < 0 || change.display_id >= kMaxResolutionDisplays ||
          change.display_key.empty() || change.display_key.size() > 1024 ||
          change.display_key.find('\0') != std::string::npos) return {};
      object["display_resolution"] = {
          {"display_id", change.display_id}, {"display_key", change.display_key},
          {"request_id", change.request_id}, {"accepted", change.accepted}};
      auto& value = object["display_resolution"];
      if (change.scale_percent) {
        // Omit geometry so legacy hosts cannot interpret this as a mode switch.
        if (change.scale_percent < 100 || change.scale_percent > 500 ||
            !(change.resolution == DisplayResolution{}) || change.viewport_scale ||
            !change.viewport_modes.empty()) return {};
        value["scale_percent"] = change.scale_percent;
      } else {
        if (!ValidDisplayResolution(change.resolution)) return {};
        value["width"] = change.resolution.width;
        value["height"] = change.resolution.height;
      }
      if (change.viewport_scale) {
        if (change.viewport_scale != 1 && change.viewport_scale != 2) return {};
        object["display_resolution"]["viewport_scale"] = change.viewport_scale;
      }
      if (change.virtual_follow) {
        if (!change.scale_percent && !ValidVirtualFollowResolution(change.resolution)) return {};
        object["display_resolution"]["virtual_follow"] = true;
        if (action.type == ControlType::display_resolution) {
          if (change.viewport_modes.size() > 2) return {};
          for (const auto& mode : change.viewport_modes) {
            if (!ValidVirtualFollowResolution(mode)) return {};
            object["display_resolution"]["viewport_modes"].push_back(
                {{"width", mode.width}, {"height", mode.height}});
          }
        }
      }
      if (action.type == ControlType::display_resolution_status)
        object["display_resolutions"] = DisplayResolutionsJson(action.display_resolutions);
      break;
    }
    case ControlType::video_settings:
    case ControlType::video_settings_status:
      if (!ValidVideoSettings(action.vs)) return {};
      object["video_settings"] = {{"quality", action.vs.quality},
                                  {"frame_rate", action.vs.frame_rate},
                                  {"preference", action.vs.preference},
                                  {"request_id", action.vs.request_id},
                                  {"accepted", action.vs.accepted}};
      break;
    case ControlType::audio_capture:
      object["audio_capture"] = action.a;
      break;
    case ControlType::create_virtual_display:
    case ControlType::virtual_display_result:
      if (!action.virtual_display_request) return {};
      object["request_id"] = action.virtual_display_request;
      if (action.type == ControlType::virtual_display_result) {
        if (action.virtual_display_slot < -1 || action.virtual_display_slot >= kMaxResolutionDisplays)
          return {};
        object["display_id"] = action.virtual_display_slot;
      }
      break;
    case ControlType::disconnect_lock_request:
    case ControlType::disconnect_lock_result:
      object["request_id"] = action.lock_request_id;
      if (action.type == ControlType::disconnect_lock_result) object["accepted"] = action.lock_accepted;
      break;
    case ControlType::microphone_request:
    case ControlType::microphone_status:
      object["microphone"] = {{"request_id", action.microphone.request_id},
                              {"state", static_cast<int>(action.microphone.state)}};
      break;
    case ControlType::display_windows:
      object["displays"] = action.window_displays;
      if (action.separate_display_cursor) object["separate_cursor"] = true;
      break;
    case ControlType::display_id:
      object["display_id"] = action.d;
      break;
    case ControlType::service_status:
      object["service_status"] =
          {{"available", action.ss.available},
           {"interactive_stage", action.ss.interactive_stage}};
      if (action.ss.elevated_input_blocked)
        object["service_status"]["elevated_input_blocked"] = true;
      break;
    case ControlType::service_command:
      object["service_command"] = {{"flag", action.c.flag}};
      break;
    case ControlType::privacy_command:
      object["privacy_command"] = {{"flag", action.pc.flag},
                                   {"block_local_input", action.pc.block_local_input}};
      break;
    case ControlType::privacy_status:
      object["privacy_status"] = {{"state", action.ps.state},
          {"supported", action.ps.supported},
          {"input_block_supported", action.ps.input_block_supported},
          {"overlay_active", action.ps.overlay_active},
          {"input_blocked", action.ps.input_blocked},
          {"remote_paused", action.ps.remote_paused},
          {"revision", action.ps.revision}, {"reason", action.ps.reason},
          {"local_unlock_revision", action.ps.local_unlock_revision}};
      if (action.ps.physical_displays_off)
        object["privacy_status"]["physical_displays_off"] = true;
      if (action.ps.supported && action.ps.lock_screen_supported)
        object["privacy_status"]["lock_screen_supported"] = true;
      break;
    case ControlType::host_infomation: {
      if (action.display_revision && action.display_bindings.size() != action.i.display_num)
        return {};
      json displays = json::array();
      for (size_t i = 0; i < action.i.display_num; ++i) {
        displays.push_back(DisplayJson(
            {action.i.display_list ? action.i.display_list[i] : "",
             action.i.left ? action.i.left[i] : 0, action.i.top ? action.i.top[i] : 0,
             action.i.right ? action.i.right[i] : 0, action.i.bottom ? action.i.bottom[i] : 0},
            action.display_revision ? &action.display_bindings[i] : nullptr));
      }
      object["host_info"] = {
          {"host_name", action.i.host_name},
          {"app_version", action.i.app_version},
          {"platform", HostPlatformName(action.i.platform)},
          {"supports_privacy_screen", action.i.supports_privacy_screen},
          {"supports_video_settings", action.i.supports_video_settings},
          {"supports_microphone", action.i.supports_microphone},
          {"supports_high_frame_rate", action.i.supports_high_frame_rate},
          {"supports_video_codec_status", action.i.supports_video_codec_status},
          {"supports_text_input", action.i.supports_text_input},
          {"supports_text_focus", action.i.supports_text_focus},
          {"supports_native_touch", action.i.supports_native_touch},
          {"supports_native_pen", action.i.supports_native_pen},
          {"supports_display_windows", action.i.supports_display_windows},
          {"can_create_virtual_display", action.i.can_create_virtual_display},
          {"supports_display_input", action.i.supports_display_input},
          {"supports_separate_display_cursor", action.i.supports_separate_display_cursor},
          {"supports_relative_mouse", action.i.supports_relative_mouse},
          {"supports_precise_wheel", action.i.supports_precise_wheel},
          {"supports_side_buttons", action.i.supports_side_buttons},
          {"supports_deskhub_preview", action.i.supports_deskhub_preview},
          {"supports_deskhub_resolution", action.i.supports_deskhub_resolution},
          {"supports_deskhub_fps15", action.i.supports_deskhub_fps15},
          {"supports_deskhub_bandwidth", action.i.supports_deskhub_bandwidth},
          {"supports_file_browser", action.i.supports_file_browser},
          {"file_resume_id", action.i.file_resume_id},
          {"supports_file_drag_out", action.i.supports_file_drag_out},
          {"supports_clipboard_write_ack", action.i.supports_clipboard_write_ack},
          {"supports_chunked_clipboard_text", action.i.supports_chunked_clipboard_text},
          {"supports_file_clipboard", action.i.supports_file_clipboard},
          {"supports_clipboard_folders", action.i.supports_clipboard_folders},
          {"supports_clipboard_images", action.i.supports_clipboard_images},
          {"supports_file_paste_request", action.i.supports_file_paste_request},
          {"file_clipboard_version", action.i.file_clipboard_version},
          {"supports_cursor_image", action.i.supports_cursor_image}};
      auto& host = object["host_info"];
      if (action.display_updates_version == 1) host["display_updates_version"] = 1;
      SetHostDisplays(host, std::move(displays), action.active_display.value_or(-1),
                      action.display_revision, action.view_epoch, action.selection_request,
                      action.selection_accepted);
      if (action.prefers_ime_keys.has_value())
        object["host_info"]["prefers_ime_keys"] = *action.prefers_ime_keys;
      if (action.fixed_display && static_cast<size_t>(*action.fixed_display) < action.i.display_num)
        object["host_info"]["fixed_display"] = *action.fixed_display;
      if (action.capture_epoch) object["host_info"]["capture_epoch"] = *action.capture_epoch;
      if (action.lock_on_disconnect.has_value()) {
        object["host_info"]["lock_on_disconnect"] = *action.lock_on_disconnect;
        if (action.other_controllers_connected) object["host_info"]["other_controllers_connected"] = true;
      }
      if (action.i.uses_wayland_pointer) object["host_info"]["uses_wayland_pointer"] = true;
      if (action.i.wayland_share_ended) object["host_info"]["wayland_share_ended"] = true;
      if (action.i.vdd_unavailable) object["host_info"]["vdd_unavailable"] = true;
      if (!action.display_resolutions.empty())
        object["host_info"]["display_resolutions"] =
            DisplayResolutionsJson(action.display_resolutions);
      if (!action.preferred_display_resolutions.empty())
        object["host_info"]["preferred_display_resolutions"] =
            DisplayResolutionPreferencesJson(action.preferred_display_resolutions);
      break;
    }
    case ControlType::invalid:
    default:
      return {};
  }
  if (action.type != ControlType::host_infomation && action.display_revision) {
    object["display_revision"] = action.display_revision;
    if (action.view_epoch) object["view_epoch"] = action.view_epoch;
    if (action.binding) object["binding"] = action.binding;
    if (action.type == ControlType::display_id) object["request_id"] = action.selection_request;
  }
  return object;
}

bool RemoteAction::FromJson(const std::string& json_string,
                            RemoteAction& output) {
  bool owns_host_info = false;
  try {
    const json object = json::parse(json_string);
    // The switch below rejects unknown action types.
    int64_t type;
    if (!ReadInteger(object, "type", 0, INT_MAX, type)) return false;
    output.display_resolutions.clear();
    output.preferred_display_resolutions.clear();
    output.type = static_cast<ControlType>(type);
    output.display_updates_version = 0;
    output.display_bindings.clear();
    output.display_revision = output.binding = output.view_epoch = output.selection_request = 0;
    output.selection_accepted = false;
    const auto counter = [](const json& item, const char* key) -> uint64_t {
      auto it = item.find(key);
      return it != item.end() && it->is_number_unsigned() ? it->get<uint64_t>() : 0;
    };
    if (output.type != ControlType::host_infomation) {
      output.display_revision = counter(object, "display_revision");
      output.view_epoch = counter(object, "view_epoch");
      output.binding = counter(object, "binding");
      if (output.type == ControlType::display_id) output.selection_request = counter(object, "request_id");
    }
    output.focus_request = 0;
    if ((output.type == ControlType::mouse || output.type == ControlType::touch_frame) &&
        object.contains("focus_request")) {
      int64_t id;
      if (!ReadInteger(object, "focus_request", 1, UINT32_MAX, id)) return false;
      output.focus_request = static_cast<uint32_t>(id);
    }
    switch (output.type) {
      case ControlType::text_focus: {
        const auto& focus = object.at("text_focus");
        int64_t id, display;
        if (!ReadInteger(focus, "request_id", 1, UINT32_MAX, id) ||
            !ReadInteger(focus, "display_id", 0, kMaxResolutionDisplays - 1, display)) return false;
        const auto state = focus.at("state").get<std::string>();
        const auto it = std::find(std::begin(kFocusStates), std::end(kFocusStates), state);
        if (it == std::end(kFocusStates)) return false;
        output.focus_state = static_cast<TextFocusState>(it - std::begin(kFocusStates));
        output.focus_display = static_cast<int>(display);
        output.focus_request = static_cast<uint32_t>(id);
        break;
      }
      case ControlType::display_resolution:
      case ControlType::display_resolution_status: {
        const auto& value = object.at("display_resolution");
        auto& change = output.resolution_change;
        change = {};
        int64_t request_id = 0;
        if (!ReadDisplayKey(value, change.display_id, change.display_key) ||
            !ReadInteger(value, "request_id", 1, UINT32_MAX, request_id)) return false;
        change.request_id = uint32_t(request_id);
        change.virtual_follow = value.value("virtual_follow", json{}) == true;
        if (value.contains("scale_percent")) {
          int64_t percent;
          if (value.contains("width") || value.contains("height") || value.contains("viewport_scale") ||
              value.contains("viewport_modes") || !ReadInteger(value, "scale_percent", 100, 500, percent))
            return false;
          change.scale_percent = int(percent);
        } else if (!ReadResolution(value, change.resolution) ||
                   (change.virtual_follow && !ValidVirtualFollowResolution(change.resolution))) {
          return false;
        }
        if (value.contains("viewport_scale")) {
          int64_t scale = 0;
          if (!ReadInteger(value, "viewport_scale", 1, 2, scale)) return false;
          change.viewport_scale = int(scale);
        }
        if (output.type == ControlType::display_resolution && change.virtual_follow) {
          if (const auto modes = value.find("viewport_modes"); modes != value.end()) {
            if (!modes->is_array() || modes->size() > 2) return false;
            for (const auto& entry : *modes) {
              DisplayResolution mode;
              if (!ReadResolution(entry, mode) || !ValidVirtualFollowResolution(mode)) return false;
              change.viewport_modes.push_back(mode);
            }
          }
        }
        if (output.type == ControlType::display_resolution_status) {
          change.accepted = value.at("accepted").get<bool>();
          if (!ReadDisplayResolutions(object.at("display_resolutions"),
                                       output.display_resolutions)) return false;
        }
        break;
      }
      case ControlType::touch_frame: {
        const auto& points = object.at("contacts");
        int64_t display = 0;
        if (!ReadInteger(object, "display", 0, INT32_MAX, display) ||
            !points.is_array() || points.size() > kMaxTouchContacts) return false;
        output.touch_display = int(display);
        output.contacts.clear();
        uint32_t used = 0;
        for (const auto& p : points) {
          if (!p.is_array() || (p.size() != 4 && p.size() != 8) || !p[0].is_number_integer() ||
              !p[1].is_number_integer() || p[0] < 0 || p[0] > 31 ||
              p[1] < 0 || p[1] > 3 || !p[2].is_number() || !p[3].is_number() ||
              p[2] < 0 || p[2] > 1 || p[3] < 0 || p[3] > 1) return false;
          const int id = p[0].get<int>();
          if (used & (1u << id)) return false;
          used |= 1u << id;
          TouchContact contact{id, TouchPhase(p[1].get<int>()), p[2].get<float>(), p[3].get<float>()};
          if (p.size() == 8) {
            if (points.size() != 1 || !p[4].is_number() || p[4] < 0 || p[4] > 1 ||
                !p[5].is_number_integer() || p[5] < -90 || p[5] > 90 ||
                !p[6].is_number_integer() || p[6] < -90 || p[6] > 90 ||
                !p[7].is_number_integer() || p[7] < 0 || p[7] > (pen_barrel | pen_eraser)) return false;
            contact.pen = PenSample{p[4].get<float>(), p[5].get<int>(), p[6].get<int>(), p[7].get<int>()};
          }
          output.contacts.push_back(contact);
        }
        if (output.focus_request && !CanRequestTextFocus(output)) return false;
        break;
      }
      case ControlType::mouse: {
        const auto& mouse = object.at("mouse");
        output.pointer_sequence = mouse.value("seq", uint64_t{0});
        output.m.x = mouse.at("x").get<float>();
        output.m.y = mouse.at("y").get<float>();
        int64_t steps = 0, flag = 0;
        if (!ReadInteger(mouse, "s", -kMaxWheelSteps, kMaxWheelSteps, steps) ||
            !ReadInteger(mouse, "flag", MouseFlag::move, MouseFlag::forward_up, flag))
          return false;
        output.m.s = static_cast<int>(steps);
        output.m.flag = static_cast<MouseFlag>(flag);
        int64_t wheel_delta = 0;
        if (mouse.contains("wheel_delta") &&
            ((flag != MouseFlag::wheel_vertical && flag != MouseFlag::wheel_horizontal) ||
             !ReadInteger(mouse, "wheel_delta", INT16_MIN, INT16_MAX, wheel_delta)))
          return false;
        output.m.wheel_delta = static_cast<int>(wheel_delta);
        output.m.relative = mouse.value("relative", false);
        output.mouse_click_compatibility = !output.m.relative && output.m.flag == MouseFlag::left_up &&
                                           mouse.value("compat_click", false);
        int64_t display = -1;
        if (mouse.contains("display") && (output.m.relative ||
            !ReadInteger(mouse, "display", 0, kMaxResolutionDisplays - 1, display))) return false;
        output.mouse_display = static_cast<int>(display);
        if (!ReadMouseDelta(mouse, "dx", output.m.dx) ||
            !ReadMouseDelta(mouse, "dy", output.m.dy)) return false;
        if (output.focus_request && !CanRequestTextFocus(output)) return false;
        break;
      }
      case ControlType::text_input:
        output.text = object.at("text").get<std::string>();
        if (output.text.empty() || output.text.size() > kMaxTextInputBytes ||
            output.text.find('\0') != std::string::npos) return false;
        break;
      case ControlType::keyboard: {
        const auto& keyboard = object.at("keyboard");
        int64_t flag;
        if (!ReadInteger(keyboard, "flag", KeyFlag::key_down, KeyFlag::key_up, flag))
          return false;
        output.k.key_value = keyboard.at("key_value").get<std::size_t>();
        output.k.scan_code = keyboard.value("scan_code", 0u);
        output.k.extended = keyboard.value("extended", false);
        output.k.flag = static_cast<KeyFlag>(flag);
        output.drag_escape = output.k.key_value == 0x1b &&
                             keyboard.value("drag_escape", false);
        break;
      }
      case ControlType::keyboard_state: {
        const auto& keyboard_state_object = object.at("keyboard_state");
        output.keyboard_locks = {};
        output.ks.seq = keyboard_state_object.value("seq", 0u);
        output.ks.pressed_count = 0;
        const auto keys =
            keyboard_state_object.value("pressed_keys", json::array());
        if (!keys.is_array()) break;
        const auto read_lock = [&](const char* name) -> std::optional<bool> {
          auto it = keyboard_state_object.find(name);
          if (it == keyboard_state_object.end() || !it->is_boolean()) return {};
          return it->get<bool>();
        };
        output.keyboard_locks = {read_lock("caps_lock"), read_lock("num_lock"),
                                 read_lock("scroll_lock")};
        const std::size_t count =
            std::min(keys.size(), kMaxKeyboardStateKeys);
        for (std::size_t index = 0; index < count; ++index) {
          output.ks.pressed_keys[index].key_value =
              keys[index].at("key_value").get<std::size_t>();
          output.ks.pressed_keys[index].scan_code =
              keys[index].value("scan_code", 0u);
          output.ks.pressed_keys[index].extended =
              keys[index].value("extended", false);
        }
        output.ks.pressed_count = count;
        break;
      }
      case ControlType::cursor_image: {
        if (json_string.size() > kMaxCursorImageBase64 + 1024 ||
            object.at("encoding") != "png")
          return false;
        CursorImage image;
        int64_t width, height, x, y;
        if (!ReadCursorImageId(object.at("image_id"), image.image_id) ||
            !ReadInteger(object, "width", 1, kMaxCursorImageEdge, width) ||
            !ReadInteger(object, "height", 1, kMaxCursorImageEdge, height) ||
            !ReadInteger(object, "hotspot_x", INT32_MIN, INT32_MAX, x) ||
            !ReadInteger(object, "hotspot_y", INT32_MIN, INT32_MAX, y))
          return false;
        image.width = uint32_t(width);
        image.height = uint32_t(height);
        image.hotspot_x = int32_t(std::clamp(x, int64_t{0}, width));
        image.hotspot_y = int32_t(std::clamp(y, int64_t{0}, height));
        image.scale_factor = object.value("scale_factor", 1.0f);
        image.data = object.at("data").get<std::string>();
        if (!ValidCursorImage(image)) return false;
        const auto mask = object.find("and_xor_mask");
        if (mask != object.end() && mask->is_string() &&
            mask->get_ref<const std::string&>().size() <= kMaxCursorImageBase64 - image.data.size())
          image.and_xor_mask = mask->get<std::string>();
        output.cursor_bitmap = std::move(image);
        break;
      }
      case ControlType::cursor_state: {
        const auto& cursor_state_object = object.at("cursor_state");
        const int shape = cursor_state_object.at("shape").get<int>();
        if (shape < static_cast<int>(RemoteCursorShape::default_cursor) ||
            shape > static_cast<int>(RemoteCursorShape::nwse_resize)) {
          return false;
        }
        output.cs.image_id = 0;
        if (const auto id = cursor_state_object.find("image_id");
            id != cursor_state_object.end()) {
          uint64_t parsed_id = 0;
          if (ReadCursorImageId(*id, parsed_id)) output.cs.image_id = parsed_id;
        }
        output.cs.seq = cursor_state_object.at("seq").get<uint32_t>();
        output.cs.visible = cursor_state_object.at("visible").get<bool>();
        output.cs.shape = static_cast<RemoteCursorShape>(shape);
        const int mode = cursor_state_object.value("render_mode", 0);
        const int reason = cursor_state_object.value("hidden_reason", 0);
        // Unknown extensions from a newer peer fall back to visible/shape.
        output.cs.render_mode =
            mode >= 0 && mode <= static_cast<int>(CursorRenderMode::unknown)
                ? static_cast<CursorRenderMode>(mode)
                : CursorRenderMode::legacy;
        output.cs.hidden_reason =
            reason >= 0 &&
                    reason <= static_cast<int>(
                                  CursorHiddenReason::secure_desktop_pending)
                ? static_cast<CursorHiddenReason>(reason)
                : CursorHiddenReason::unspecified;
        output.cs.position_valid =
            cursor_state_object.value("position_valid", false);
        output.cs.x = cursor_state_object.value("x", 0.5f);
        output.cs.y = cursor_state_object.value("y", 0.5f);
        output.cs.visual_offset_x =
            cursor_state_object.value("visual_offset_x", 0.0f);
        output.cs.visual_offset_y =
            cursor_state_object.value("visual_offset_y", 0.0f);
        output.cs.display_id = cursor_state_object.value("display_id", -1);
        // Cursor state messages predating position-only echo suppression
        // always carried an authoritative position update.
        output.cs.position_update =
            cursor_state_object.value("position_update", true);
        if (!std::isfinite(output.cs.x) || !std::isfinite(output.cs.y) ||
            !std::isfinite(output.cs.visual_offset_x) ||
            !std::isfinite(output.cs.visual_offset_y)) {
          return false;
        }
        output.cs.x = std::clamp(output.cs.x, 0.0f, 1.0f);
        output.cs.y = std::clamp(output.cs.y, 0.0f, 1.0f);
        output.cs.visual_offset_x =
            std::clamp(output.cs.visual_offset_x, -1.0f, 1.0f);
        output.cs.visual_offset_y =
            std::clamp(output.cs.visual_offset_y, -1.0f, 1.0f);
        break;
      }
      case ControlType::video_codec_status: {
        const auto encoder = object.at("video_codec").at("encoder").get<std::string>();
        if (encoder.size() >= sizeof(output.vcs.encoder) ||
            std::any_of(encoder.begin(), encoder.end(), [](unsigned char c) {
              return c < 32 || c > 126;
            })) return false;
        std::memcpy(output.vcs.encoder, encoder.c_str(), encoder.size() + 1);
        const auto& codec = object.at("video_codec");
        output.vcs.capture_method[0] = '\0';
        if (const auto field = codec.find("capture_method"); field != codec.end() && field->is_string()) {
          const auto& method = field->get_ref<const std::string&>();
          if (method.size() < sizeof(output.vcs.capture_method) &&
              std::all_of(method.begin(), method.end(), [](unsigned char c) { return c >= 32 && c <= 126; }))
            std::memcpy(output.vcs.capture_method, method.c_str(), method.size() + 1);
        }
        const auto stream = codec.value("hevc_timeout_stream", std::string{});
        if (stream.size() >= sizeof(output.vcs.hevc_timeout_stream) ||
            stream.find('\0') != std::string::npos) return false;
        std::memcpy(output.vcs.hevc_timeout_stream, stream.c_str(), stream.size() + 1);
        break;
      }
      case ControlType::video_settings:
      case ControlType::video_settings_status: {
        const auto& settings = object.at("video_settings");
        for (const auto* field : {"quality", "frame_rate", "preference"}) {
          if (!settings.at(field).is_number_integer()) return false;
          const auto value = settings.at(field).get<int64_t>();
          if (value < 0 || value > kVideoFrameRates.back()) return false;
        }
        output.vs = {settings.at("quality").get<int>(),
                     settings.at("frame_rate").get<int>(),
                     settings.at("preference").get<int>()};
        if (!ValidVideoSettings(output.vs)) return false;
        const auto& request_id = settings.at("request_id");
        if (!request_id.is_number_integer() || request_id.get<int64_t>() < 0 ||
            request_id.get<uint64_t>() > UINT32_MAX)
          return false;
        output.vs.request_id = request_id.get<uint32_t>();
        output.vs.accepted = settings.value("accepted", false);
        break;
      }
      case ControlType::audio_capture:
        output.a = object.at("audio_capture").get<bool>();
        break;
      case ControlType::create_virtual_display:
      case ControlType::virtual_display_result: {
        int64_t id, slot = -1;
        if (!ReadInteger(object, "request_id", 1, UINT32_MAX, id) ||
            (output.type == ControlType::virtual_display_result &&
             !ReadInteger(object, "display_id", -1, kMaxResolutionDisplays - 1, slot))) return false;
        output.virtual_display_request = static_cast<uint32_t>(id);
        output.virtual_display_slot = static_cast<int>(slot);
        break;
      }
      case ControlType::disconnect_lock_request:
      case ControlType::disconnect_lock_result: {
        int64_t id;
        if (!ReadInteger(object, "request_id", 1, UINT32_MAX, id)) return false;
        output.lock_request_id = static_cast<uint32_t>(id);
        output.lock_accepted = output.type == ControlType::disconnect_lock_result && object.at("accepted").get<bool>();
        break;
      }
      case ControlType::microphone_request:
      case ControlType::microphone_status: {
        const auto& mic = object.at("microphone");
        const auto max_state = output.type == ControlType::microphone_request
                                   ? MicrophoneState::ready : MicrophoneState::unavailable;
        int64_t id, state;
        if (!ReadInteger(mic, "request_id", 1, UINT32_MAX, id) ||
            !ReadInteger(mic, "state", 0, static_cast<int>(max_state), state)) return false;
        output.microphone = {static_cast<uint32_t>(id), static_cast<MicrophoneState>(state)};
        break;
      }
      case ControlType::display_windows: {
        const auto& displays = object.at("displays");
        if (!displays.is_array() || displays.size() > kMaxResolutionDisplays) return false;
        std::vector<int> slots;
        for (const auto& value : displays) {
          if (!value.is_number_integer() || value < 0 || value >= kMaxResolutionDisplays)
            return false;
          slots.push_back(value.get<int>());
        }
        std::sort(slots.begin(), slots.end());
        if (std::adjacent_find(slots.begin(), slots.end()) != slots.end()) return false;
        output.window_displays = std::move(slots);
        output.separate_display_cursor = object.value("separate_cursor", false);
        break;
      }
      case ControlType::display_id:
        output.d = object.at("display_id").get<int>();
        break;
      case ControlType::service_status: {
        const auto& service_status_object = object.at("service_status");
        output.ss.available = service_status_object.value("available", false);
        output.ss.elevated_input_blocked =
            service_status_object.value("elevated_input_blocked", false);
        const std::string stage = service_status_object.value(
            "interactive_stage", std::string());
        std::strncpy(output.ss.interactive_stage, stage.c_str(),
                     sizeof(output.ss.interactive_stage) - 1);
        output.ss.interactive_stage[sizeof(output.ss.interactive_stage) - 1] =
            '\0';
        break;
      }
      case ControlType::service_command: {
        int64_t flag;
        if (!ReadInteger(object.at("service_command"), "flag", ServiceCommandFlag::send_sas,
                         ServiceCommandFlag::lock_workstation, flag))
          return false;
        output.c.flag = static_cast<ServiceCommandFlag>(flag);
        break;
      }
      case ControlType::privacy_command: {
        const auto& command = object.at("privacy_command");
        const int flag = command.at("flag").get<int>();
        if (flag < 0 || flag > 3) return false;
        output.pc.flag = static_cast<PrivacyCommandFlag>(flag);
        output.pc.block_local_input = command.at("block_local_input").get<bool>();
        break;
      }
      case ControlType::privacy_status: {
        const auto& status = object.at("privacy_status");
        const int state = status.at("state").get<int>();
        const auto reason = status.at("reason").get<std::string>();
        if (state < 0 || state > 5 || reason.size() >= sizeof(output.ps.reason) ||
            reason.find('\0') != std::string::npos) return false;
        output.ps.state = static_cast<PrivacyState>(state);
        output.ps.supported = status.at("supported").get<bool>();
        output.ps.input_block_supported = status.at("input_block_supported").get<bool>();
        output.ps.overlay_active = status.at("overlay_active").get<bool>();
        output.ps.input_blocked = status.at("input_blocked").get<bool>();
        output.ps.remote_paused = status.at("remote_paused").get<bool>();
        output.ps.physical_displays_off = output.ps.state == PrivacyState::on &&
            status.value("physical_displays_off", json{}) == true;
        output.ps.lock_screen_supported = output.ps.supported &&
            status.value("lock_screen_supported", json{}) == true;
        output.ps.revision = status.at("revision").get<uint32_t>();
        output.ps.local_unlock_revision = 0;
        if (const auto event = status.find("local_unlock_revision"); event != status.end()) {
          if (!event->is_number_integer() || event->get<int64_t>() < 0 ||
              event->get<uint64_t>() > UINT32_MAX) return false;
          output.ps.local_unlock_revision = event->get<uint32_t>();
        }
        std::memcpy(output.ps.reason, reason.c_str(), reason.size() + 1);
        // Never render a contradictory success from a malformed peer.
        if (output.ps.state == PrivacyState::on &&
            (!output.ps.supported || !output.ps.overlay_active || output.ps.remote_paused)) return false;
        break;
      }
      case ControlType::host_infomation: {
        ResetHostInfo(output.i);
        owns_host_info = true;
        const auto& host_info_object = object.at("host_info");
        output.prefers_ime_keys.reset();
        if (auto it = host_info_object.find("prefers_ime_keys");
            it != host_info_object.end() && it->is_boolean())
          output.prefers_ime_keys = it->get<bool>();
        output.lock_on_disconnect.reset();
        if (auto it = host_info_object.find("lock_on_disconnect"); it != host_info_object.end() && it->is_boolean())
          output.lock_on_disconnect = it->get<bool>();
        output.other_controllers_connected = host_info_object.value("other_controllers_connected", json{}) == true;
        // A corrupt optional preference must not prevent a connection.
        if (const auto preferences = host_info_object.find("preferred_display_resolutions");
            preferences != host_info_object.end())
          ReadDisplayResolutionPreferences(*preferences,
                                           output.preferred_display_resolutions);
        if (const auto modes = host_info_object.find("display_resolutions");
            modes != host_info_object.end() &&
            !ReadDisplayResolutions(*modes, output.display_resolutions)) return false;
        const auto platform = host_info_object.find("platform");
        if (platform != host_info_object.end() && platform->is_string()) {
          output.i.platform =
              ParseHostPlatform(platform->get_ref<const std::string&>());
        }
        const auto app_version = host_info_object.find("app_version");
        if (app_version != host_info_object.end() && app_version->is_string()) {
          const auto& version = app_version->get_ref<const std::string&>();
          if (version.size() < sizeof(output.i.app_version) &&
              version.find('\0') == std::string::npos) {
            std::memcpy(output.i.app_version, version.c_str(), version.size() + 1);
          }
        }
        const auto privacy_support =
            host_info_object.find("supports_privacy_screen");
        output.i.supports_privacy_screen =
            privacy_support != host_info_object.end() &&
            privacy_support->is_boolean() && privacy_support->get<bool>();
        output.i.supports_text_input =
            host_info_object.value("supports_text_input", false);
        output.i.supports_text_focus = host_info_object.value("supports_text_focus", false);
        output.i.supports_native_touch = host_info_object.value("supports_native_touch", false);
        output.i.supports_native_pen = host_info_object.value("supports_native_pen", false);
        output.i.uses_wayland_pointer = host_info_object.value("uses_wayland_pointer", false);
        output.i.wayland_share_ended = host_info_object.value("wayland_share_ended", false);
        output.i.vdd_unavailable = host_info_object.value("vdd_unavailable", false);
        output.i.supports_display_input = host_info_object.value("supports_display_input", false);
        output.i.supports_separate_display_cursor = host_info_object.value("supports_separate_display_cursor", false);
        output.i.can_create_virtual_display = host_info_object.value("can_create_virtual_display", false);
        output.i.display_windows_reported = host_info_object.contains("supports_display_windows");
        output.i.supports_display_windows = host_info_object.value("supports_display_windows", false);
        output.i.supports_precise_wheel = host_info_object.value("supports_precise_wheel", false);
        output.i.supports_side_buttons = host_info_object.value("supports_side_buttons", false);
        output.i.supports_relative_mouse =
            host_info_object.value("supports_relative_mouse", false);
        output.i.supports_high_frame_rate =
            host_info_object.value("supports_high_frame_rate", false);
        output.i.supports_video_settings =
            host_info_object.value("supports_video_settings", false);
        output.i.supports_microphone = host_info_object.value("supports_microphone", false);
        output.i.supports_video_codec_status =
            host_info_object.value("supports_video_codec_status", false);
        output.i.supports_deskhub_preview =
            host_info_object.value("supports_deskhub_preview", false);
        output.i.supports_deskhub_resolution =
            host_info_object.value("supports_deskhub_resolution", false);
        output.i.supports_deskhub_fps15 =
            host_info_object.value("supports_deskhub_fps15", false);
        output.i.supports_deskhub_bandwidth =
            host_info_object.value("supports_deskhub_bandwidth", false);
        output.i.supports_file_browser =
            host_info_object.value("supports_file_browser", false);
        if (const auto run = host_info_object.find("file_resume_id");
            run != host_info_object.end() && run->is_string()) {
          const auto& id = run->get_ref<const std::string&>();
          if (id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string::npos)
            std::copy_n(id.c_str(), 33, output.i.file_resume_id);
        }
        output.i.supports_file_drag_out = host_info_object.value("supports_file_drag_out", false);
        output.i.supports_clipboard_write_ack = host_info_object.value("supports_clipboard_write_ack", false);
        output.i.supports_chunked_clipboard_text =
            host_info_object.value("supports_chunked_clipboard_text", false);
        output.i.supports_file_clipboard =
            host_info_object.value("supports_file_clipboard", false);
        output.i.file_clipboard_version = host_info_object.value("file_clipboard_version", 0);
        output.i.supports_clipboard_folders = host_info_object.value("supports_clipboard_folders", false);
        output.i.supports_clipboard_images = host_info_object.value("supports_clipboard_images", false);
        output.i.supports_file_paste_request = host_info_object.value("supports_file_paste_request", false);
        output.i.supports_cursor_image = host_info_object.value("supports_cursor_image", false);
        const std::string host_name =
            host_info_object.at("host_name").get<std::string>();
        CopyHostName(output.i, host_name);

        const auto& displays = host_info_object.at("displays");
        if (!displays.is_array()) return false;
        output.i.display_num =
            host_info_object.at("display_num").get<std::size_t>();
        if (output.i.display_num != displays.size()) return false;
        const auto slot = [&](const char* field) -> std::optional<int> {
          auto it = host_info_object.find(field);
          if (it == host_info_object.end() || !it->is_number_unsigned() ||
              it->get<uint64_t>() >= output.i.display_num) return {};
          return it->get<int>();
        };
        output.fixed_display = slot("fixed_display");
        output.active_display = slot("active_display");
        if (counter(host_info_object, "display_updates_version") == 1) {
          output.display_updates_version = 1;
          if (host_info_object.contains("display_revision")) {
            output.display_revision = counter(host_info_object, "display_revision");
            output.view_epoch = counter(host_info_object, "view_epoch");
            if (!output.display_revision || !output.view_epoch || displays.empty() ||
                displays.size() > kMaxResolutionDisplays) return false;
            std::set<std::string> names;
            for (const auto& item : displays) {
              auto& slot = output.display_bindings.emplace_back();
              if (!item.at("available").get<bool>()) {
                if (item.contains("binding") || item.contains("stream_id") ||
                    item.at("name") != "" || item.at("left") != 0 || item.at("right") != 0 ||
                    item.at("top") != 0 || item.at("bottom") != 0) return false;
                continue;
              }
              slot.binding = counter(item, "binding");
              slot.stream_id = item.at("stream_id").get<std::string>();
              if (!slot.binding || slot.stream_id.empty() || slot.stream_id.size() > 127 ||
                  slot.stream_id.find('\0') != std::string::npos || !names.insert(slot.stream_id).second ||
                  item.at("left").get<int>() >= item.at("right").get<int>() ||
                  item.at("top").get<int>() >= item.at("bottom").get<int>()) return false;
            }
            if (host_info_object.contains("active_display") &&
                (!output.active_display || !output.display_bindings[*output.active_display].binding)) return false;
            if (const auto result = host_info_object.find("selection_result"); result != host_info_object.end()) {
              output.selection_request = counter(*result, "request_id");
              output.selection_accepted = result->at("accepted").get<bool>();
              if (!output.selection_request) return false;
            }
          }
        }
        output.capture_epoch.reset();
        if (auto it = host_info_object.find("capture_epoch"); it != host_info_object.end() &&
            it->is_number_unsigned() && it->get<uint64_t>() <= UINT32_MAX)
          output.capture_epoch = it->get<uint32_t>();
        if (!AllocateHostDisplays(output.i, output.i.display_num)) {
          FreeRemoteAction(output);
          return false;
        }

        for (std::size_t index = 0; index < output.i.display_num; ++index) {
          const std::string name =
              displays[index].at("name").get<std::string>();
          output.i.display_list[index] =
              static_cast<char*>(std::malloc(name.size() + 1));
          if (!output.i.display_list[index]) {
            FreeRemoteAction(output);
            return false;
          }
          std::memcpy(output.i.display_list[index], name.c_str(),
                      name.size() + 1);
          output.i.left[index] = displays[index].at("left").get<int>();
          output.i.top[index] = displays[index].at("top").get<int>();
          output.i.right[index] = displays[index].at("right").get<int>();
          output.i.bottom[index] = displays[index].at("bottom").get<int>();
        }
        break;
      }
      default:
        return false;
    }
    return true;
  } catch (const std::exception& exception) {
    if (owns_host_info) {
      FreeRemoteAction(output);
    }
    std::fprintf(stderr, "Failed to parse RemoteAction JSON: %s\n",
                 exception.what());
    return false;
  }
}

bool HostSupportsRelativeMouse() {
#if defined(_WIN32) || (defined(__APPLE__) && TARGET_OS_OSX) || \
    (defined(__linux__) && !defined(__ANDROID__) && !defined(__OHOS__))
  return true;
#else
  return false;
#endif
}

void FreeRemoteAction(RemoteAction& action) {
  if (action.type != ControlType::host_infomation) return;

  if (action.i.display_list) {
    for (std::size_t index = 0; index < action.i.display_num; ++index) {
      std::free(action.i.display_list[index]);
    }
  }
  std::free(action.i.display_list);
  std::free(action.i.left);
  std::free(action.i.top);
  std::free(action.i.right);
  std::free(action.i.bottom);
  ResetHostInfo(action.i);
}

bool RemoteDisplayCatalog::Stamp(RemoteAction& action) {
  if (action.type == ControlType::host_infomation) {
    action.display_updates_version = 1;
    return true;
  }
  std::lock_guard lock(mutex_);
  if (!revision_) return true;
  int slot = active_;
  switch (action.type) {
    case ControlType::display_id: slot = action.d; break;
    case ControlType::display_resolution: slot = action.resolution_change.display_id; break;
    case ControlType::mouse:
      if (action.mouse_display >= 0) slot = action.mouse_display;
      break;
    case ControlType::touch_frame: slot = action.touch_display; break;
    case ControlType::display_windows:
      action.display_revision = revision_;
      return true;
    default: return true;
  }
  if (!Valid(slot)) return false;
  if (action.type == ControlType::display_id) {
    action.selection_request = ++next_;
    pending_slot_ = slot;
  } else if ((action.type == ControlType::mouse || action.type == ControlType::touch_frame) &&
             slot == active_ && (pending_slot_ >= 0 || !ready_)) {
    return false;
  }
  action.display_revision = revision_;
  action.view_epoch = epoch_;
  action.binding = slots_[slot].binding;
  return true;
}

}  // namespace crossdesk
