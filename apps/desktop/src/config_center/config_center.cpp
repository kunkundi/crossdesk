#include "history_server_endpoint.h"
#include "config_center.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstring>
#include <cstdint>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <string_view>
#include <vector>

#include "SimpleIni.h"
#include "autostart.h"
#include "common/filesystem_utf8.h"
#include "platform/autostart_backend.h"
#include "rd_log.h"
#include <minirtc.h>

#ifdef _WIN32
#include "platform/windows/runtime_daemon.h"
#include "platform/windows/service/autostart_control.h"
#endif

#ifdef __APPLE__
#include "platform/macos/runtime_daemon.h"
#endif

#if defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/runtime_daemon.h"
#endif

namespace crossdesk {

struct ConfigCenter::IniStorage : CSimpleIniA {
  SlintBackendPreference slint_backend = SlintBackendPreference::automatic;
  std::vector<StartingBitrateCorrection> invalid_start_bitrates;
  std::set<std::string> clipboard_disabled_devices;
  std::set<std::string> inverted_wheel_devices;
  std::mutex mapping_mutex;
  std::map<std::string, std::string> keyboard_mappings;
  nlohmann::json stream_window_sizes = nlohmann::json::object();
};

namespace {

ProxySettings ReadProxy(const CSimpleIniA& ini, const char* section) {
  ProxySettings p;
  const std::string legacy = ini.GetValue(section, "signaling_proxy", "");
  const std::string mode = ini.GetValue(section, "network_proxy_mode", legacy.empty() ? "0" : "3");
  p.mode = mode.size() == 1 && mode[0] >= '0' && mode[0] <= '3'
      ? static_cast<ProxyMode>(mode[0] - '0') : static_cast<ProxyMode>(-1);
  p.url = p.mode == ProxyMode::SignalingOnly ? legacy : ini.GetValue(section, "network_proxy_url", "");
  const auto normalized = p.Full() ? ConfigCenter::NormalizeNetworkProxy(p.url)
                                   : ConfigCenter::NormalizeSignalingProxy(p.url);
  if (normalized) p.url = *normalized;
  p.username = ini.GetValue(section, "network_proxy_user", "");
  p.credential = ini.GetValue(section, "network_proxy_credential", "");
  return p;
}

void WriteProxy(CSimpleIniA& ini, const char* section, const ProxySettings& p) {
  ini.SetLongValue(section, "network_proxy_mode", static_cast<long>(p.mode));
  ini.SetValue(section, "network_proxy_url", p.Full() ? p.url.c_str() : "");
  ini.SetValue(section, "signaling_proxy", p.mode == ProxyMode::SignalingOnly ? p.url.c_str() : "");
  ini.SetValue(section, "network_proxy_user", p.username.c_str());
  ini.SetValue(section, "network_proxy_credential", p.credential.c_str());
}

std::optional<ConfigCenter::VIDEO_ENCODE_FORMAT> VideoFormatFromSetting(long value) {
  using Format = ConfigCenter::VIDEO_ENCODE_FORMAT;
  switch (value) {
    case 0:  // Combined H.264/H.265 in the previous release.
#ifdef CROSSDESK_WIN7
      return Format::H264;
#else
      return Format::H265;
#endif
    case static_cast<long>(Format::H265):
      return Format::H265;
    case static_cast<long>(Format::H264):
      return Format::H264;
    case static_cast<long>(Format::AV1):
      return Format::AV1;
    default:
      return std::nullopt;
  }
}

bool ValidStreamWindowSize(std::int64_t width, std::int64_t height) {
  return width >= 640 && height >= 360 && width <= 32768 && height <= 32768;
}

bool IsValidInputSensitivity(std::int64_t percent) {
  return percent >= 10 && percent <= 500;
}

int ReadStartingBitrate(const CSimpleIniA& ini, const char* section,
                        const char* key, int fallback,
                        std::vector<ConfigCenter::StartingBitrateCorrection>* invalid = nullptr) {
  const char* value = ini.GetValue(section, key, nullptr);
  if (!value) return fallback;
  const char* end = value + std::strlen(value);
  int bps = 0;
  const auto parsed = std::from_chars(value, end, bps);
  if (parsed.ec != std::errc{} || parsed.ptr != end ||
      bps < 300'000 || bps > 20'000'000) {
    if (invalid) {
      // Keep a short printable value for the notice. Malformed text and long
      // input still identify the affected key without breaking the layout.
      const bool printable = end - value <= 24 &&
          std::all_of(value, end, [](unsigned char ch) { return ch >= 32 && ch <= 126; });
      invalid->push_back({key, printable ? std::string(value, end) : std::string{}, fallback});
    }
    LOG_WARN("Invalid {} configuration, using {} bps", key, fallback);
    return fallback;
  }
  return bps;
}

}  // namespace

ConfigCenter::ConfigCenter(const std::filesystem::path& config_path, LoadMode mode)
    : config_path_(config_path), ini_(std::make_unique<IniStorage>()) {
  ini_->SetUnicode(true);
  Load(mode);
}

ConfigCenter::~ConfigCenter() {}

ConfigCenter::LANGUAGE ConfigCenter::LanguageFromSetting(long value) {
  if (value == kSystemLanguageSetting) return LANGUAGE::SYSTEM;
  if (value < 0 || value > static_cast<long>(LANGUAGE::SYSTEM)) return LANGUAGE::ENGLISH;
  return static_cast<LANGUAGE>(value > kSystemLanguageSetting ? value - 1 : value);
}

int ConfigCenter::LanguageSettingValue(LANGUAGE language) {
  if (language == LANGUAGE::SYSTEM) return kSystemLanguageSetting;
  const int index = static_cast<int>(language);
  return index >= kSystemLanguageSetting ? index + 1 : index;
}

std::vector<ConfigCenter::StartingBitrateCorrection> ConfigCenter::TakeInvalidStartingBitrates() {
  return std::exchange(ini_->invalid_start_bitrates, {});
}

int ConfigCenter::Load(LoadMode mode) {
  ini_->invalid_start_bitrates.clear();
  SI_Error rc = ini_->LoadFile(config_path_.c_str());
  if (rc < 0) {
    std::error_code error;
    if (std::filesystem::exists(config_path_, error) || error) {
      // An unreadable existing configuration must not silently disable access
      // restrictions or overwrite the user's settings with default values.
      trusted_devices_only_.store(true);
      ip_direct_only_.store(true);
      clipboard_sync_enabled_.store(false);
      LOG_ERROR("Cannot read existing configuration; disabling ID connections and clipboard sync and restricting LAN access");
      return -1;
    }
    if (mode == LoadMode::RepairFile) Save();
    return -1;
  }

  const std::string_view backend = ini_->GetValue(section_, "slint_backend", "auto");
  const auto selected = std::find(kSlintBackendNames.begin(), kSlintBackendNames.end(), backend);
  ini_->slint_backend = selected == kSlintBackendNames.end()
      ? SlintBackendPreference::automatic
      : static_cast<SlintBackendPreference>(selected - kSlintBackendNames.begin());

  bool persist_config_migration = false;
  // Hardware codecs are always preferred, with software fallback in MiniRTC.
  persist_config_migration |= ini_->Delete(section_, "hardware_video_codec");
  // These options now belong only to the active remote connection. Discard
  // legacy local defaults so they cannot affect this host or new connections.
  persist_config_migration |= ini_->Delete(section_, "video_quality");
  persist_config_migration |= ini_->Delete(section_, "video_frame_rate");
  persist_config_migration |= ini_->Delete(section_, "video_adaptation_policy");
  persist_config_migration |= ini_->Delete(section_, "video_content_type");
  persist_config_migration |= ini_->Delete(section_, "screen_content");
  persist_config_migration |=
      ini_->Delete(section_, "enable_desktop_quality_optimization");
  persist_config_migration |=
      ini_->Delete(section_, "enable_minimize_to_tray");
  persist_config_migration |= ini_->Delete(section_, "silent_autostart");
  // The legacy global flag carries no release identity.
  persist_config_migration |=
      ini_->Delete(section_, "sponsorship_prompt_dismissed");

  language_ = LanguageFromSetting(
      ini_->GetLongValue(section_, "language", LanguageSettingValue(language_)));
  theme_preference_ = ParseThemePreference(ini_->GetValue(section_, "theme", "system"));

  enable_ip_direct_ = ini_->GetBoolValue(section_, "enable_ip_direct", true);
  ip_direct_only_ = ini_->GetBoolValue(section_, "ip_direct_only", false);
  connection_mode_ =
      enable_ip_direct_ &&
              std::strcmp(ini_->GetValue(section_, "connection_mode", "id"), "ip") == 0
          ? CONNECTION_MODE::DIRECT_IP
          : CONNECTION_MODE::DEVICE_ID;

  // Windows selects the capture backend automatically; discard old forced choices.
  persist_config_migration |= ini_->Delete(section_, "screen_capture_method");

  desktop_realtime_rate_control_.store(ini_->GetBoolValue(
      section_, "desktop_realtime_rate_control", ini_->GetBoolValue(section_, "nvenc_single_pass", true)));
  if (ini_->Delete(section_, "nvenc_single_pass")) {
    ini_->SetBoolValue(section_, "desktop_realtime_rate_control", desktop_realtime_rate_control_.load());
    persist_config_migration = true;
  }
  const long codec = ini_->GetLongValue(section_, "video_encode_format", 0);
#ifdef CROSSDESK_WIN7
  video_encode_format_ = VideoFormatFromSetting(codec).value_or(VIDEO_ENCODE_FORMAT::H264);
#else
  video_encode_format_ = VideoFormatFromSetting(codec).value_or(VIDEO_ENCODE_FORMAT::H265);
#endif
  if (codec != static_cast<long>(video_encode_format_)) {
    ini_->SetLongValue(section_, "video_encode_format", static_cast<long>(video_encode_format_));
    persist_config_migration = true;
  }

  const char* turn_mode_value = ini_->GetValue(section_, "turn_mode", nullptr);
  if (turn_mode_value != nullptr && strlen(turn_mode_value) > 0) {
    const long parsed_turn_mode = ini_->GetLongValue(
        section_, "turn_mode", static_cast<long>(turn_mode_));
    if (MiniRtcIsValidTurnMode(parsed_turn_mode)) {
      turn_mode_ = static_cast<TURN_MODE>(parsed_turn_mode);
    } else {
      LOG_WARN("Invalid TURN mode [{}], using auto UDP/TCP",
               parsed_turn_mode);
      turn_mode_ = TURN_MODE::AUTO_UDP_TCP;
    }
  } else {
    const bool legacy_enable_turn = ini_->GetBoolValue(
        section_, "enable_turn", turn_mode_ != TURN_MODE::DISABLED);
    turn_mode_ = legacy_enable_turn ? TURN_MODE::AUTO_UDP_TCP
                                    : TURN_MODE::DISABLED;
    ini_->SetLongValue(section_, "turn_mode", static_cast<long>(turn_mode_));
    persist_config_migration = true;
  }
  // Migrate the former user switch. Keep true in the file for older builds,
  // while the current application always requests encrypted native media.
  if (!ini_->GetBoolValue(section_, "enable_srtp", false)) {
    ini_->SetBoolValue(section_, "enable_srtp", true);
    persist_config_migration = true;
  }
  direct_start_bitrate_bps_ = ReadStartingBitrate(
      *ini_, section_, "direct_start_bitrate_bps", kDefaultDirectStartBitrateBps,
      &ini_->invalid_start_bitrates);
  relay_start_bitrate_bps_ = ReadStartingBitrate(
      *ini_, section_, "relay_start_bitrate_bps", kDefaultRelayStartBitrateBps,
      &ini_->invalid_start_bitrates);
  disable_receiver_padding_probing_ = ini_->GetBoolValue(
      section_, "disable_receiver_padding_probing",
      kDefaultDisableReceiverPaddingProbing);
  if (!ini_->GetValue(section_, "disable_receiver_padding_probing", nullptr)) {
    ini_->SetBoolValue(section_, "disable_receiver_padding_probing",
                      disable_receiver_padding_probing_);
    persist_config_migration = true;
  }
  // Populate old configurations and repair invalid values so the file shows
  // the estimates that will actually be used for subsequent connections.
  for (const auto& entry :
       {std::make_pair("direct_start_bitrate_bps", direct_start_bitrate_bps_),
        std::make_pair("relay_start_bitrate_bps", relay_start_bitrate_bps_)}) {
    if (std::to_string(entry.second) != ini_->GetValue(section_, entry.first, "")) {
      ini_->SetLongValue(section_, entry.first, entry.second);
      persist_config_migration = true;
    }
  }
  enable_self_hosted_ =
      ini_->GetBoolValue(section_, "enable_self_hosted", enable_self_hosted_);

  {
    std::lock_guard lock(proxy_mutex_);
    proxy_ = ReadProxy(*ini_, section_);
#ifdef _WIN32
    if (const char* sealed = ini_->GetValue(section_, "network_proxy_sealed", nullptr)) {
      if (!ImportProxyCredential(proxy_, config_path_.parent_path(), sealed))
        return -1;
      ini_->Delete(section_, "network_proxy_sealed");
      persist_config_migration = true;
    }
#endif
    if (!ValidProxySettings(proxy_)) LOG_WARN("Invalid ID proxy configuration");
  }
  const char* signal_server_host_value =
      ini_->GetValue(section_, "signal_server_host", nullptr);
  if (signal_server_host_value != nullptr &&
      strlen(signal_server_host_value) > 0) {
    signal_server_host_ = signal_server_host_value;
  } else {
    signal_server_host_ = "";
  }
  const char* signal_server_port_value =
      ini_->GetValue(section_, "signal_server_port", nullptr);
  if (signal_server_port_value != nullptr &&
      strlen(signal_server_port_value) > 0) {
    signal_server_port_ =
        static_cast<int>(ini_->GetLongValue(section_, "signal_server_port", 0));
  } else {
    signal_server_port_ = 0;
  }
  server_list_valid_ = true;
  saved_servers_.clear();
  if (const char* raw = ini_->GetValue(section_, "saved_signal_servers", nullptr)) {
    const auto list = nlohmann::json::parse(raw, nullptr, false);
    server_list_valid_ = list.is_object() && list.contains("version") &&
        list["version"] == 1 && list.contains("servers") && list["servers"].is_array();
    std::set<std::string> keys;
    if (server_list_valid_) {
      for (const auto& row : list["servers"]) {
        if (!row.is_object() || !row.contains("name") || !row["name"].is_string() ||
            !row.contains("host") || !row["host"].is_string() || !row.contains("port") ||
            !row["port"].is_number_integer() || row["port"] < 1 || row["port"] > 65535) {
          server_list_valid_ = false;
          break;
        }
        auto server = SignalServer::Parse(row["host"], row["port"], row["name"]);
        if (!server || !keys.insert(server->Key()).second) {
          server_list_valid_ = false;
          break;
        }
        saved_servers_.push_back(std::move(*server));
      }
    }
    if (!server_list_valid_) {
      saved_servers_.clear();
      LOG_ERROR("Cannot read saved servers. Preserving the original list");
    }
  } else if (auto old = SignalServer::Parse(signal_server_host_, signal_server_port_)) {
    saved_servers_.push_back(*old);
    if (mode == LoadMode::RepairFile && !SaveServers(saved_servers_))
      LOG_WARN("Could not migrate saved server list");
  }
  enable_autostart_ =
      ini_->GetBoolValue(section_, "enable_autostart", enable_autostart_);
  enable_daemon_ = ini_->GetBoolValue(section_, "enable_daemon", enable_daemon_);
  enable_privacy_screen_.store(
      ini_->GetBoolValue(section_, "enable_privacy_screen", false));
  privacy_local_unlock_allowed_.store(
      ini_->GetBoolValue(section_, "privacy_local_unlock_allowed", true));
#ifdef __APPLE__
  auto_virtual_display_.store(ini_->GetBoolValue(section_, "auto_virtual_display", true));
  macos_immersive_fullscreen_.store(ini_->GetBoolValue(section_, "macos_immersive_fullscreen", true));
#endif
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  // Older versions allowed both switches to be set. Display-off took precedence.
  // Never switch to display-off implicitly on Windows x86. On macOS 13, use
  // a black cover for a profile that requests physical display isolation.
  auto privacy_mode = kPrivacyScreenModes[0];
  if (ini_->GetBoolValue(section_, "privacy_display_off", false)) {
    privacy_mode = IsPrivacyScreenModeSupported(PrivacyScreenMode::display_off)
                       ? PrivacyScreenMode::display_off : PrivacyScreenMode::black;
  } else if (ini_->GetBoolValue(section_, "privacy_black_screen", false)) {
    privacy_mode = PrivacyScreenMode::black;
  }
  privacy_screen_mode_.store(privacy_mode);
#endif
  mute_local_audio_.store(ini_->GetBoolValue(section_, "mute_local_audio", false));
  auto_switch_microphone_input_.store(
      ini_->GetBoolValue(section_, "auto_switch_microphone_input", true));
#ifdef _WIN32
  capture_all_audio_outputs_.store(ini_->GetBoolValue(section_, "capture_all_audio_outputs", false));
#endif
  lock_on_disconnect_.store(
      ini_->GetBoolValue(section_, "lock_on_disconnect", false));
  keep_awake_ = ParseKeepAwakeMode(ini_->GetValue(section_, "keep_awake", "off"))
                    .value_or(KeepAwakeMode::off);
  roughtime_enabled_.store(ini_->GetBoolValue(section_, "enable_roughtime", false));
  trusted_devices_only_.store(
      ini_->GetValue(section_, "trusted_devices_only", nullptr) != nullptr &&
      ini_->GetBoolValue(section_, "trusted_devices_only", true));
  save_remote_previews_.store(
      ini_->GetBoolValue(section_, "save_remote_previews", true));
  pause_video_when_minimized_.store(
      ini_->GetBoolValue(section_, "pause_video_when_minimized", true));
  use_remote_cursor_.store(ini_->GetBoolValue(section_, "use_remote_cursor", true));
  clipboard_sync_enabled_.store(ini_->GetBoolValue(section_, "clipboard_sync_enabled", true));
  auto read_devices = [&](const char* key) {
    std::set<std::string> devices;
    const auto values = nlohmann::json::parse(ini_->GetValue(section_, key, "[]"), nullptr, false);
    if (values.is_array()) {
      for (const auto& device : values)
        if (device.is_string()) devices.insert(device.get<std::string>());
    }
    return devices;
  };
  ini_->clipboard_disabled_devices = read_devices("clipboard_disabled_devices");
  ini_->inverted_wheel_devices = read_devices("inverted_wheel_devices");
  const auto profiles = nlohmann::json::parse(
      ini_->GetValue(section_, "keyboard_mappings", "{}"), nullptr, false);
  ini_->keyboard_mappings.clear();
  if (profiles.is_object()) {
    for (const auto& [scope, profile] : profiles.items())
      if (profile.is_string()) ini_->keyboard_mappings.emplace(scope, profile.get<std::string>());
  }
  swap_macos_ctrl_cmd_.store(
      ini_->GetBoolValue(section_, "swap_macos_ctrl_cmd", true));
  const auto shortcut = [&](shortcuts::Action action, const char* name) {
    const long value = ini_->GetLongValue(section_, name, shortcuts::kDefaults[action]);
    return value >= 0 && value <= 0x1fff && shortcuts::Valid(action, static_cast<int>(value))
               ? static_cast<int>(value) : shortcuts::kDefaults[action];
  };
  local_shortcuts_.bindings = {
      shortcut(shortcuts::Fullscreen, "shortcut_fullscreen"),
      shortcut(shortcuts::ExitGame, "shortcut_exit_game"),
      shortcut(shortcuts::ReleaseGallery, "shortcut_release_gallery"),
      shortcut(shortcuts::PreviousTab, "shortcut_previous_tab"),
      shortcut(shortcuts::NextTab, "shortcut_next_tab"),
      shortcut(shortcuts::ToggleWindow, "shortcut_toggle_window"),
      shortcut(shortcuts::PrivacyUnlock, "shortcut_privacy_unlock"),
      shortcut(shortcuts::CycleCursor, "shortcut_cycle_cursor")};
  const long disabled = ini_->GetLongValue(section_, "shortcut_disabled_mask", 0);
  local_shortcuts_.disabled = disabled > 0 ? disabled : 0;
  // Preserve existing custom shortcuts if an older profile already uses the new default.
  for (auto action : {shortcuts::ToggleWindow, shortcuts::PrivacyUnlock, shortcuts::CycleCursor}) {
    const auto active = LocalShortcuts();
    for (int i = 0; i < action; ++i)
      if (active[action] && active[i] == active[action]) local_shortcuts_.disabled.set(action);
  }
  if (shortcuts::Conflict(LocalShortcuts())) {
    local_shortcuts_.bindings = shortcuts::kDefaults;
    local_shortcuts_.disabled = disabled > 0 ? disabled : 0;
  }
#ifdef _WIN32
  global_keyboard_hook_.store(ini_->GetBoolValue(section_, "global_keyboard_hook", true));
#endif
  auto read_sensitivity = [&](const char* key) {
    const long percent = ini_->GetLongValue(section_, key, 100);
    return IsValidInputSensitivity(percent) ? static_cast<int>(percent) : 100;
  };
  mouse_sensitivity_percent_ = read_sensitivity("mouse_sensitivity_percent");
  legacy_wheel_sensitivity_percent_ = read_sensitivity("wheel_sensitivity_percent");
  const auto devices = nlohmann::json::parse(
      ini_->GetValue(section_, "device_wheel_sensitivity", "{}"), nullptr, false);
  device_wheel_sensitivity_.clear();
  if (devices.is_object()) {
    for (const auto& [device, value] : devices.items()) {
      if (!device.empty() && value.is_number_integer() &&
          IsValidInputSensitivity(value.get<std::int64_t>()))
        device_wheel_sensitivity_.emplace(device, value.get<int>());
    }
  }
  auto sizes = nlohmann::json::parse(
      ini_->GetValue(section_, "device_stream_window_sizes", "{}"), nullptr, false);
  ini_->stream_window_sizes = sizes.is_object() ? std::move(sizes) : nlohmann::json::object();
  portable_service_prompt_suppressed_ =
      ini_->GetBoolValue(section_, "portable_service_prompt_suppressed",
                        portable_service_prompt_suppressed_);
  last_presented_release_ = ini_->GetValue(
      section_, "last_presented_release",
      ini_->GetValue(section_, "sponsorship_prompt_dismissed_version", ""));
  auto_download_updates_ = ini_->GetBoolValue(
      section_, "auto_download_updates", kDefaultAutoDownloadUpdates);
  auto_install_updates_ = ini_->GetBoolValue(section_, "auto_install_updates", false);

  confirm_file_transfer_close_ =
      ini_->GetBoolValue(section_, "confirm_file_transfer_close", true);
  const char* file_transfer_save_path_value =
      ini_->GetValue(section_, "file_transfer_save_path", nullptr);
  if (file_transfer_save_path_value != nullptr &&
      strlen(file_transfer_save_path_value) > 0) {
    file_transfer_save_path_ = file_transfer_save_path_value;
  } else {
    file_transfer_save_path_ = "";
  }

  if (mode == LoadMode::RepairFile && persist_config_migration && CommitIni() < 0) {
    return -1;
  }

  return 0;
}

namespace {
int CommitIniFile(const CSimpleIniA& ini, const std::filesystem::path& path, bool warn_only) {
  // Write beside the destination and rename only after a complete save. A
  // failed write must not truncate the last usable configuration.
  const auto log_failure = [warn_only](const std::string& message) {
    if (warn_only) LOG_WARN("{}", message);
    else LOG_ERROR("{}", message);
  };
  static std::atomic<unsigned long> sequence{0};
  auto temporary = path;
  temporary += ".tmp-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
      "-" + std::to_string(sequence++);
  std::error_code error;
  if (ini.SaveFile(temporary.c_str()) < 0) {
    log_failure("Failed to write configuration: " + PathToUtf8(path));
    std::filesystem::remove(temporary, error);
    return -1;
  }
  const auto previous = std::filesystem::status(path, error);
  if (!error && std::filesystem::is_regular_file(previous)) {
    std::filesystem::permissions(temporary, previous.permissions(), error);
    if (error) {
      log_failure("Failed to preserve configuration permissions: " + error.message());
      std::filesystem::remove(temporary, error);
      return -1;
    }
  }
  std::filesystem::rename(temporary, path, error);
  if (!error) return 0;
  log_failure("Failed to replace configuration " + PathToUtf8(path) + ": " + error.message());
  std::filesystem::remove(temporary, error);
  return -1;
}
}  // namespace

int ConfigCenter::CommitIni(bool warn_only) {
  return CommitIniFile(*ini_, config_path_, warn_only);
}

int ConfigCenter::StoreValues(
    std::initializer_list<std::pair<const char*, std::string>> values) {
  std::vector<std::pair<const char*, std::optional<std::string>>> previous;
  for (const auto& value : values) {
    const char* old = ini_->GetValue(section_, value.first, nullptr);
    previous.emplace_back(value.first, old ? std::optional<std::string>(old) : std::nullopt);
    ini_->SetValue(section_, value.first, value.second.c_str());
  }
  if (CommitIni() == 0) return 0;
  for (const auto& value : previous) {
    if (value.second) ini_->SetValue(section_, value.first, value.second->c_str());
    else ini_->Delete(section_, value.first);
  }
  return -1;
}

int ConfigCenter::Save() {
  ini_->SetValue(section_, "slint_backend", SlintBackendName(GetSlintBackend()));
  ini_->SetValue(section_, "theme", kThemePreferenceNames[static_cast<unsigned>(GetThemePreference())]);
  ini_->SetLongValue(section_, "language", LanguageSettingValue(language_));
  ini_->SetValue(section_, "connection_mode",
                connection_mode_ == CONNECTION_MODE::DIRECT_IP ? "ip" : "id");
  ini_->SetBoolValue(section_, "enable_ip_direct", enable_ip_direct_);
  ini_->SetBoolValue(section_, "ip_direct_only", ip_direct_only_);
  ini_->SetBoolValue(section_, "desktop_realtime_rate_control", desktop_realtime_rate_control_.load());
  ini_->SetLongValue(section_, "video_encode_format",
                    static_cast<long>(video_encode_format_));
  ini_->SetLongValue(section_, "turn_mode", static_cast<long>(turn_mode_));
  ini_->SetLongValue(section_, "direct_start_bitrate_bps", direct_start_bitrate_bps_);
  ini_->SetLongValue(section_, "relay_start_bitrate_bps", relay_start_bitrate_bps_);
  ini_->SetBoolValue(section_, "disable_receiver_padding_probing",
                    disable_receiver_padding_probing_);
  ini_->SetBoolValue(section_, "enable_turn",
                    turn_mode_ != TURN_MODE::DISABLED);
  ini_->SetBoolValue(section_, "enable_srtp", true);
  ini_->SetBoolValue(section_, "enable_self_hosted", enable_self_hosted_);

  WriteProxy(*ini_, section_, GetProxySettings());

  // only save when self hosted
  if (enable_self_hosted_) {
    ini_->SetValue(section_, "signal_server_host", signal_server_host_.c_str());
    ini_->SetLongValue(section_, "signal_server_port",
                      static_cast<long>(signal_server_port_));
  }

  ini_->SetBoolValue(section_, "enable_autostart", enable_autostart_);
  ini_->SetBoolValue(section_, "enable_daemon", enable_daemon_);
  ini_->SetBoolValue(section_, "enable_privacy_screen",
                    enable_privacy_screen_.load());
  ini_->SetBoolValue(section_, "privacy_local_unlock_allowed",
                    privacy_local_unlock_allowed_.load());
#ifdef __APPLE__
  ini_->SetBoolValue(section_, "auto_virtual_display", auto_virtual_display_.load());
  ini_->SetBoolValue(section_, "macos_immersive_fullscreen", macos_immersive_fullscreen_.load());
#endif
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  const auto privacy_mode = GetPrivacyScreenMode();
  ini_->SetBoolValue(section_, "privacy_black_screen", privacy_mode == PrivacyScreenMode::black);
  ini_->SetBoolValue(section_, "privacy_display_off", privacy_mode == PrivacyScreenMode::display_off);
#endif
  ini_->SetBoolValue(section_, "mute_local_audio", mute_local_audio_.load());
  ini_->SetBoolValue(section_, "auto_switch_microphone_input", AutoSwitchMicrophoneInput());
#ifdef _WIN32
  ini_->SetBoolValue(section_, "capture_all_audio_outputs", capture_all_audio_outputs_.load());
#endif
  ini_->SetBoolValue(section_, "lock_on_disconnect", lock_on_disconnect_.load());
  ini_->SetValue(section_, "keep_awake", KeepAwakeName(GetKeepAwakeMode()));
  ini_->SetBoolValue(section_, "enable_roughtime", IsRoughtimeEnabled());
  ini_->SetBoolValue(section_, "trusted_devices_only", trusted_devices_only_.load());
  ini_->SetBoolValue(section_, "save_remote_previews",
                    save_remote_previews_.load());
  ini_->SetBoolValue(section_, "pause_video_when_minimized",
                    pause_video_when_minimized_.load());
  ini_->SetBoolValue(section_, "use_remote_cursor", use_remote_cursor_.load());
  ini_->SetBoolValue(section_, "clipboard_sync_enabled", clipboard_sync_enabled_.load());
  ini_->SetBoolValue(section_, "swap_macos_ctrl_cmd",
                    swap_macos_ctrl_cmd_.load());
#ifdef _WIN32
  ini_->SetBoolValue(section_, "global_keyboard_hook", global_keyboard_hook_.load());
#endif
  ini_->SetLongValue(section_, "mouse_sensitivity_percent", GetMouseSensitivityPercent());
  ini_->SetBoolValue(section_, "portable_service_prompt_suppressed",
                    portable_service_prompt_suppressed_);
  ini_->SetValue(section_, "last_presented_release",
                last_presented_release_.c_str());
  ini_->SetBoolValue(section_, "auto_download_updates", auto_download_updates_);
  ini_->SetBoolValue(section_, "auto_install_updates", auto_install_updates_);

  ini_->SetBoolValue(section_, "confirm_file_transfer_close", confirm_file_transfer_close_);
  ini_->SetValue(section_, "file_transfer_save_path",
                file_transfer_save_path_.c_str());

  SI_Error rc = CommitIni();
  if (rc < 0) {
    return -1;
  }

  return 0;
}

std::string ConfigCenter::ExportSharedHostConfig(std::optional<bool> ip_only,
                                                 std::optional<bool> enable_ip) const {
  CSimpleIniA host;
  host.SetUnicode(true);
  host.SetLongValue(section_, "shared_identity_config_version", 1);
  host.SetBoolValue(section_, "enable_self_hosted", enable_self_hosted_);
  auto proxy = GetProxySettings();
  WriteProxy(host, section_, proxy);
#ifdef _WIN32
  if (!proxy.credential.empty())
    host.SetValue(section_, "network_proxy_sealed",
        ExportProxyCredential(proxy, config_path_.parent_path()).c_str());
#endif
  host.SetValue(section_, "signal_server_host", signal_server_host_.c_str());
  host.SetLongValue(section_, "signal_server_port", signal_server_port_);
  host.SetLongValue(section_, "turn_mode", static_cast<long>(turn_mode_));
  host.SetLongValue(section_, "direct_start_bitrate_bps", direct_start_bitrate_bps_);
  host.SetLongValue(section_, "relay_start_bitrate_bps", relay_start_bitrate_bps_);
  host.SetBoolValue(section_, "disable_receiver_padding_probing",
                    disable_receiver_padding_probing_);
  const bool realtime_rc = desktop_realtime_rate_control_.load();
  host.SetBoolValue(section_, "desktop_realtime_rate_control", realtime_rc);
  // Older persistent hosts still read the NVIDIA-only spelling.
  host.SetBoolValue(section_, "nvenc_single_pass", realtime_rc);
  host.SetLongValue(section_, "video_encode_format", static_cast<long>(video_encode_format_));
  host.SetBoolValue(section_, "enable_roughtime", IsRoughtimeEnabled());
  host.SetBoolValue(section_, "trusted_devices_only", trusted_devices_only_.load());
  host.SetBoolValue(section_, "lock_on_disconnect", lock_on_disconnect_.load());
  host.SetValue(section_, "keep_awake", KeepAwakeName(GetKeepAwakeMode()));
  host.SetBoolValue(section_, "enable_privacy_screen", false);
  host.SetBoolValue(section_, "save_remote_previews", false);
  host.SetBoolValue(section_, "enable_ip_direct", enable_ip.value_or(enable_ip_direct_));
  host.SetBoolValue(section_, "shared_lan_policy", true);
  host.SetBoolValue(section_, "ip_direct_only", ip_only.value_or(IsIpDirectOnly()));
  std::string contents;
  host.Save(contents);
  return contents;
}

int ConfigCenter::ApplySharedHostConfig(const std::string& contents, bool* save_failed,
                                        bool import_ip_policy, bool apply_lan_availability,
                                        bool allow_server_change) {
  if (save_failed) *save_failed = false;
  CSimpleIniA host;
  host.SetUnicode(true);
  if (host.LoadData(contents.c_str(), contents.size()) < 0 ||
      host.GetLongValue(section_, "shared_identity_config_version", 0) != 1) return -1;
  // Only bootstrap may import the policy. Ordinary asynchronous config
  // snapshots cannot re-enable ID behind the separate policy handshake.
  const bool ip_only = import_ip_policy
      ? host.GetBoolValue(section_, "ip_direct_only", false) : IsIpDirectOnly();
  // Older hosts hardcoded enable_ip_direct=false for their headless copy.
  const bool enable_ip = (import_ip_policy || apply_lan_availability) &&
      host.GetBoolValue(section_, "shared_lan_policy", false)
      ? host.GetBoolValue(section_, "enable_ip_direct", false) : enable_ip_direct_;
  const bool self_hosted = host.GetBoolValue(section_, "enable_self_hosted", false);
  const auto proxy = ReadProxy(host, section_);
  if (!ValidProxySettings(proxy)) return -1;
  const std::string server = host.GetValue(section_, "signal_server_host", "");
  const long port = host.GetLongValue(section_, "signal_server_port", 0);
  if (!allow_server_change && (self_hosted != enable_self_hosted_ ||
      (self_hosted && (server != signal_server_host_ || port != signal_server_port_)))) return -1;
  const long turn = host.GetLongValue(section_, "turn_mode", static_cast<long>(turn_mode_));
  const bool realtime_rc = host.GetBoolValue(section_, "desktop_realtime_rate_control",
      host.GetBoolValue(section_, "nvenc_single_pass", desktop_realtime_rate_control_.load()));
  const auto format = VideoFormatFromSetting(host.GetLongValue(
      section_, "video_encode_format", static_cast<long>(video_encode_format_)));
  const int direct_bps = ReadStartingBitrate(
      host, section_, "direct_start_bitrate_bps", kDefaultDirectStartBitrateBps);
  const int relay_bps = ReadStartingBitrate(
      host, section_, "relay_start_bitrate_bps", kDefaultRelayStartBitrateBps);
  const bool disable_receiver_padding_probing = host.GetBoolValue(
      section_, "disable_receiver_padding_probing",
      kDefaultDisableReceiverPaddingProbing);
  const bool roughtime = host.GetBoolValue(section_, "enable_roughtime", false);
  const bool trusted = host.GetBoolValue(section_, "trusted_devices_only", false);
  const bool lock = host.GetBoolValue(section_, "lock_on_disconnect", lock_on_disconnect_.load());
  const auto keep_awake = ParseKeepAwakeMode(
      host.GetValue(section_, "keep_awake", KeepAwakeName(GetKeepAwakeMode())));
  MiniRtcSignalServerAddress address{};
  if (!keep_awake || !MiniRtcIsValidTurnMode(turn) || !format ||
      (self_hosted && (port < 1 || port > 65535 ||
       MiniRtcParseSignalServerAddress(server.data(), server.size(), &address) != 0))) return -1;
#ifdef _WIN32
  const auto old_proxy = GetProxySettings();
  const auto directory = config_path_.parent_path();
  if (!ImportProxyCredential(proxy, directory, host.GetValue(section_, "network_proxy_sealed", ""))) return -1;
#endif
  if (StoreValues({{"enable_ip_direct", enable_ip ? "true" : "false"},
                   {"ip_direct_only", ip_only ? "true" : "false"},
                   {"enable_self_hosted", self_hosted ? "true" : "false"},
                   {"signaling_proxy", proxy.mode == ProxyMode::SignalingOnly ? proxy.url : ""},
                   {"network_proxy_mode", std::to_string(static_cast<int>(proxy.mode))},
                   {"network_proxy_url", proxy.Full() ? proxy.url : ""},
                   {"network_proxy_user", proxy.username}, {"network_proxy_credential", proxy.credential},
                   {"signal_server_host", server}, {"signal_server_port", std::to_string(port)},
                   {"turn_mode", std::to_string(turn)}, {"video_encode_format", std::to_string(static_cast<int>(*format))},
                   {"desktop_realtime_rate_control", realtime_rc ? "true" : "false"},
                   {"direct_start_bitrate_bps", std::to_string(direct_bps)},
                   {"relay_start_bitrate_bps", std::to_string(relay_bps)},
                   {"disable_receiver_padding_probing",
                    disable_receiver_padding_probing ? "true" : "false"},
                   {"enable_roughtime", roughtime ? "true" : "false"},
                   {"trusted_devices_only", trusted ? "true" : "false"},
                   {"keep_awake", KeepAwakeName(*keep_awake)},
                   {"lock_on_disconnect", lock ? "true" : "false"}}) != 0) {
#ifdef _WIN32
    if (old_proxy.credential != proxy.credential) RemoveProxyPassword(proxy, directory);
#endif
    if (save_failed) *save_failed = true;
    return -1;
  }
  ip_direct_only_ = ip_only;
  enable_ip_direct_ = enable_ip;
  enable_self_hosted_ = self_hosted;
  { std::lock_guard lock(proxy_mutex_); proxy_ = proxy; }
#ifdef _WIN32
  if (old_proxy.credential != proxy.credential) RemoveProxyPassword(old_proxy, directory);
#endif
  signal_server_host_ = server;
  signal_server_port_ = static_cast<int>(port);
  turn_mode_ = static_cast<TURN_MODE>(turn);
  direct_start_bitrate_bps_ = direct_bps;
  relay_start_bitrate_bps_ = relay_bps;
  disable_receiver_padding_probing_ = disable_receiver_padding_probing;
  desktop_realtime_rate_control_.store(realtime_rc);
  video_encode_format_ = *format;
  roughtime_enabled_.store(roughtime);
  trusted_devices_only_.store(trusted);
  lock_on_disconnect_.store(lock);
  keep_awake_ = *keep_awake;
  return 0;
}

// setters

int ConfigCenter::SetSlintBackend(SlintBackendPreference backend) {
  if (static_cast<unsigned>(backend) >= kSlintBackendNames.size()) return -1;
  if (backend == GetSlintBackend()) return 0;
  if (StoreValues({{"slint_backend", SlintBackendName(backend)}}) != 0) return -1;
  ini_->slint_backend = backend;
  return 0;
}

int ConfigCenter::SetThemePreference(ThemePreference theme) {
  const auto index = static_cast<unsigned>(theme);
  if (index >= kThemePreferenceNames.size()) return -1;
  if (theme == GetThemePreference()) return 0;
  if (StoreValues({{"theme", kThemePreferenceNames[index]}}) != 0) return -1;
  theme_preference_ = theme;
  return 0;
}

int ConfigCenter::SetLanguage(LANGUAGE language) {
  const int value = static_cast<int>(language);
  if (value < 0 || value > static_cast<int>(LANGUAGE::SYSTEM)) return -1;
  if (StoreValues({{"language", std::to_string(LanguageSettingValue(language))}}) != 0) return -1;
  language_ = language;
  return 0;
}

int ConfigCenter::SetConnectionMode(CONNECTION_MODE mode) {
  if (mode != CONNECTION_MODE::DEVICE_ID && mode != CONNECTION_MODE::DIRECT_IP) {
    return -1;
  }
  if (mode == CONNECTION_MODE::DIRECT_IP && !IsIpDirectEnabled()) return -1;
  if (mode == CONNECTION_MODE::DEVICE_ID && ip_direct_only_) return -1;
  if (mode == connection_mode_) return 0;
  if (StoreValues({{"connection_mode",
                    mode == CONNECTION_MODE::DIRECT_IP ? "ip" : "id"}}) != 0) {
    return -1;
  }
  connection_mode_ = mode;
  return 0;
}

int ConfigCenter::SetNetworkAccess(bool enable_ip, bool ip_only) {
  if (enable_ip == enable_ip_direct_ && ip_only == ip_direct_only_) return 0;
  const auto mode = enable_ip ? connection_mode_ : CONNECTION_MODE::DEVICE_ID;
  if (StoreValues({{"enable_ip_direct", enable_ip ? "true" : "false"},
                   {"ip_direct_only", ip_only ? "true" : "false"},
                   {"connection_mode", mode == CONNECTION_MODE::DIRECT_IP ? "ip" : "id"}}) != 0)
    return -1;
  enable_ip_direct_ = enable_ip;
  ip_direct_only_ = ip_only;
  connection_mode_ = mode;
  return 0;
}

int ConfigCenter::MirrorHostIpPolicy(bool only, std::optional<bool> enable_ip) {
  // RTC callbacks immediately follow the protected machine snapshot. Retry a
  // failed user-cache write on later heartbeats, even if live policy matches.
  UsePersistedHostIpPolicy(only, enable_ip);
  if (ini_->GetBoolValue(section_, "ip_direct_only", false) == only &&
      ini_->GetBoolValue(section_, "enable_ip_direct", true) == enable_ip_direct_) return 0;
  return StoreValues({{"ip_direct_only", only ? "true" : "false"},
                      {"enable_ip_direct", enable_ip_direct_ ? "true" : "false"}});
}

int ConfigCenter::SetDesktopRealtimeRateControl(bool enabled) {
  if (desktop_realtime_rate_control_.load() == enabled) return 0;
  if (StoreValues({{"desktop_realtime_rate_control", enabled ? "true" : "false"}}) != 0) return -1;
  desktop_realtime_rate_control_.store(enabled);
  return 0;
}

int ConfigCenter::SetVideoEncodeFormat(VIDEO_ENCODE_FORMAT format) {
  if (std::find(kVideoEncodeFormats.begin(), kVideoEncodeFormats.end(), format) ==
      kVideoEncodeFormats.end()) return -1;
  if (StoreValues({{"video_encode_format", std::to_string(static_cast<int>(format))}}) != 0) return -1;
  video_encode_format_ = format;
  return 0;
}

int ConfigCenter::SetTurnMode(TURN_MODE mode) {
  if (!MiniRtcIsValidTurnMode(static_cast<long>(mode))) return -1;
  if (StoreValues({{"turn_mode", std::to_string(static_cast<int>(mode))},
                   {"enable_turn", mode == TURN_MODE::DISABLED ? "false" : "true"}}) != 0) return -1;
  turn_mode_ = mode;
  return 0;
}

int ConfigCenter::SetRoughtimeEnabled(bool enabled) {
  if (enabled == IsRoughtimeEnabled()) return 0;
  if (StoreValues({{"enable_roughtime", enabled ? "true" : "false"}}) != 0) return -1;
  roughtime_enabled_.store(enabled);
  return 0;
}

int ConfigCenter::SetForceRelay(bool force_relay) {
  // Other settings share this save path. Keep an explicit transport or disabled TURN
  // when the user leaves the checkbox in its current state.
  if (force_relay == IsForceRelay()) return 0;
  return SetTurnMode(force_relay ? TURN_MODE::FORCE_UDP_TCP : TURN_MODE::AUTO_UDP_TCP);
}

std::optional<std::string> ConfigCenter::NormalizeSignalingProxy(const std::string& proxy) {
  char url[MiniRtcSignalingProxyCapacity];
  if (MiniRtcNormalizeSignalingProxy(proxy.data(), proxy.size(), url, sizeof(url)) != 0)
    return std::nullopt;
  return std::string(url);
}

std::optional<std::string> ConfigCenter::NormalizeNetworkProxy(const std::string& value) {
  char url[MiniRtcSignalingProxyCapacity];
  if (MiniRtcNormalizeNetworkProxy(value.data(), value.size(), url, sizeof(url)) != 0) return {};
  return std::string(url);
}
ProxySettings ConfigCenter::GetProxySettings() const {
  std::lock_guard lock(proxy_mutex_);
  return proxy_;
}
bool ConfigCenter::GetProxyPassword(const ProxySettings& p, std::string& password) const {
  return LoadProxyPassword(p, config_path_.parent_path(), password);
}
HttpProxyRoute ConfigCenter::GetUpdateProxy() const {
  const auto p = GetProxySettings();
  HttpProxyRoute route;
  route.valid = ValidProxySettings(p);
  if (p.Full()) {
    route.url = p.url;
    route.username = p.username;
    route.valid = route.valid && GetProxyPassword(p, route.password);
  }
  return route;
}

int ConfigCenter::SetProxySettings(ProxySettings p, const std::optional<std::string>& password) {
  const auto old = GetProxySettings();
  const auto dir = config_path_.parent_path();
  if (password && !SaveProxyPassword(p, dir, *password)) return -1;
  if (!ValidProxySettings(p)) return -1;
  if (p == old) return 0;
  if (StoreValues({{"network_proxy_mode", std::to_string(static_cast<int>(p.mode))},
        {"signaling_proxy", p.mode == ProxyMode::SignalingOnly ? p.url : ""},
        {"network_proxy_url", p.Full() ? p.url : ""},
        {"network_proxy_user", p.username}, {"network_proxy_credential", p.credential}}) != 0) {
    if (password) RemoveProxyPassword(p, dir);
    return -1;
  }
  { std::lock_guard lock(proxy_mutex_); proxy_ = p; }
  if (old.credential != p.credential) RemoveProxyPassword(old, dir);
  return 0;
}
#ifdef _WIN32
bool ConfigCenter::RestoreNetworkFromHostConfig(const std::string& snapshot) {
  CSimpleIniA host;
  host.SetUnicode(true);
  if (host.LoadData(snapshot.data(), snapshot.size()) < 0 ||
      host.GetLongValue(section_, "shared_identity_config_version", 0) != 1) return false;
  const auto proxy = ReadProxy(host, section_);
  const auto directory = config_path_.parent_path();
  return ImportProxyCredential(proxy, directory, host.GetValue(section_, "network_proxy_sealed", "")) &&
         SetProxySettings(proxy) == 0 &&
         SetRoughtimeEnabled(host.GetBoolValue(section_, "enable_roughtime", false)) == 0;
}
#endif

int ConfigCenter::SetSignalingProxy(const std::string& proxy) {
  auto url = NormalizeSignalingProxy(proxy);
  if (!url) return -1;
  return SetProxySettings({url->empty() ? ProxyMode::Off : ProxyMode::SignalingOnly, *url});
}
int ConfigCenter::PublicProxySignalPort() { return CROSSDESK_PUBLIC_PROXY_WSS_PORT; }

MiniRtcPeerPtr* ConfigCenter::CreateIdPeer(const MiniRtcParams* params, const char* log, MiniRtcVideoCodec codec,
                                           std::optional<bool> self_hosted) const {
  if (!params) return nullptr;
  const auto p = GetProxySettings();
  if (!ValidProxySettings(p)) return nullptr;
  MiniRtcPeerPtr* peer = nullptr;
  if (!p.Full()) {
    peer = MiniRtcCreatePeerWithSignalingProxy(params, log, codec, p.url.c_str());
  } else {
    std::string password;
    if (!GetProxyPassword(p, password)) return nullptr;
    const MiniRtcNetworkProxy route{sizeof(route), MiniRtcNetworkProxyVersion, p.url.c_str(),
                                    p.username.c_str(), password.c_str()};
    // A server switch probes the candidate before it becomes the active server.
    auto routed = *params;
    if (!self_hosted.value_or(IsSelfHosted())) routed.signal_server_port = PublicProxySignalPort();
    peer = MiniRtcCreatePeerWithNetworkProxy(&routed, log, codec, &route);
  }
  // The active cache also covers portable builds and the unattended host.
  if (peer && config_path_.has_parent_path())
    MiniRtcSetIcePathCacheDirectory(peer, PathToUtf8(config_path_.parent_path()).c_str());
  return peer;
}

std::optional<SignalServer> SignalServer::Parse(const std::string& address, int port,
                                                 std::string name) {
  MiniRtcSignalServerAddress parsed{};
  if (MiniRtcParseSignalServerAddress(address.data(), address.size(), &parsed) != 0 ||
      name.size() > 192 || std::any_of(name.begin(), name.end(),
          [](unsigned char c) { return c < 32 || c == 127; })) return {};
  if (parsed.host[0] == '[') {
    in6_addr address_bytes{};
    const std::string literal(parsed.host);
    if (inet_pton(AF_INET6, literal.substr(1, literal.size() - 2).c_str(), &address_bytes) != 1)
      return {};
  }
  if (parsed.port) port = parsed.port;
  if (port < 1 || port > 65535) return {};
  return SignalServer{std::move(name), std::string(parsed.host) + parsed.target, port};
}

std::string SignalServer::Key() const {
  return Public() ? std::string{} : HistoryServerEndpoint(host, port);
}

SignalServer ConfigCenter::ActiveServer() const {
  if (!IsSelfHosted()) return {};
  return SignalServer{"", signal_server_host_, signal_server_port_};
}

bool ConfigCenter::SaveServers(const std::vector<SignalServer>& servers) {
  if (!server_list_valid_) return false;
  if (servers == saved_servers_ && ini_->GetValue(section_, "saved_signal_servers", nullptr))
    return true;
  auto rows = nlohmann::json::array();
  std::set<std::string> keys;
  for (const auto& server : servers) {
    if (SignalServer::Parse(server.host, server.port, server.name) != server ||
        !keys.insert(server.Key()).second) return false;
    rows.push_back({{"name", server.name}, {"host", server.host}, {"port", server.port}});
  }
  const nlohmann::json data{{"version", 1}, {"servers", std::move(rows)}};
  if (StoreValues({{"saved_signal_servers", data.dump()}}) != 0) return false;
  saved_servers_ = servers;
  return true;
}

bool ConfigCenter::SelectServer(const SignalServer& server, const std::function<bool()>& publish) {
  if (!server.Public() && SignalServer::Parse(server.host, server.port, server.name) != server)
    return false;
  const auto previous_host = signal_server_host_;
  const auto previous_port = signal_server_port_;
  const auto previous_enabled = enable_self_hosted_;
  const auto save = [&] {
    return StoreValues({{"enable_self_hosted", enable_self_hosted_ ? "true" : "false"},
                        {"signal_server_host", signal_server_host_},
                        {"signal_server_port", std::to_string(signal_server_port_)}});
  };
  enable_self_hosted_ = !server.Public();
  if (enable_self_hosted_) {
    signal_server_host_ = server.host;
    signal_server_port_ = server.port;
  }
  const bool stored = save() == 0;
  if (stored && (!publish || publish())) return true;

  // The machine snapshot is authoritative. Never let a failed publication
  // become the source of a later heartbeat, even if the local disk fails too.
  signal_server_host_ = previous_host;
  signal_server_port_ = previous_port;
  enable_self_hosted_ = previous_enabled;
  if (stored && save() != 0) {
    ini_->SetBoolValue(section_, "enable_self_hosted", previous_enabled);
    ini_->SetValue(section_, "signal_server_host", previous_host.c_str());
    ini_->SetLongValue(section_, "signal_server_port", previous_port);
    LOG_ERROR("Could not restore the local server configuration");
  }
  return false;
}

int ConfigCenter::SetServerHost(const std::string& host) {
  MiniRtcSignalServerAddress address{};
  if (MiniRtcParseSignalServerAddress(host.data(), host.size(), &address) != 0) return -1;
  if (address.port) return SetServerEndpoint(host, address.port);
  const auto normalized = std::string(address.host) + address.target;
  if (StoreValues({{"signal_server_host", normalized}}) != 0) return -1;
  signal_server_host_ = normalized;
  return 0;
}

int ConfigCenter::SetServerEndpoint(const std::string& host, int port) {
  MiniRtcSignalServerAddress address{};
  if (MiniRtcParseSignalServerAddress(host.data(), host.size(), &address) != 0) return -1;
  if (address.port) port = address.port;
  if (port < 1 || port > 65535) return -1;
  const auto normalized = std::string(address.host) + address.target;
  if (StoreValues({{"signal_server_host", normalized},
                   {"signal_server_port", std::to_string(port)}}) != 0) return -1;
  signal_server_host_ = normalized;
  signal_server_port_ = port;
  return 0;
}

int ConfigCenter::SetServerPort(int port) {
  if (port < 1 || port > 65535 || StoreValues({{"signal_server_port", std::to_string(port)}}) != 0) return -1;
  signal_server_port_ = port;
  return 0;
}

int ConfigCenter::SetSelfHosted(bool enabled) {
  if (enabled && (signal_server_host_.empty() || signal_server_port_ < 1 || signal_server_port_ > 65535)) return -1;
  if (StoreValues({{"enable_self_hosted", enabled ? "true" : "false"}}) != 0) return -1;
  enable_self_hosted_ = enabled;
  return 0;
}

#if defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
namespace {
bool LegacyAutostartEnabled(const CSimpleIniA& ini) {
  return ini.GetBoolValue("Settings", "enable_autostart", false) &&
         !ini.GetBoolValue("Settings", "autostart_tray_migrated", false);
}

bool MigrateLoginEntry(bool restore_missing) {
#if defined(__linux__) && !defined(__OHOS__)
  platform::AutostartEntry entry;
  return entry.Read("CrossDesk") && entry.Migrate("CrossDesk", restore_missing);
#else
  return platform::MigrateLegacyAutostart("CrossDesk") &&
         (!restore_missing || IsAutostartEnabled("CrossDesk") || EnableAutostart("CrossDesk"));
#endif
}
}  // namespace

bool ConfigCenter::MigrateAutostart() {
  const bool restore = LegacyAutostartEnabled(*ini_);
  if (!MigrateLoginEntry(restore)) return false;
  // Record success once, so later removals in the system startup manager stick.
  return !restore || StoreValues({{"autostart_tray_migrated", "true"}}) == 0;
}

bool ConfigCenter::MigrateAutostartFromFile(const std::string& config_path,
                                           bool client_running) {
  CSimpleIniA ini;
  ini.SetUnicode(true);
  if (ini.LoadFile(config_path.c_str()) < 0) return false;
  const bool restore = LegacyAutostartEnabled(ini);
  if (!MigrateLoginEntry(restore)) return false;
  // A running client owns this file. Otherwise only mark the login migration;
  // unrelated settings must reach the GUI exactly as the user entered them.
  if (client_running || !restore) return true;
  ini.SetBoolValue("Settings", "autostart_tray_migrated", true);
  return CommitIniFile(ini, config_path, false) == 0;
}
#endif

#ifdef _WIN32
int ConfigCenter::SetAutostart(bool enabled, std::string& error,
                               const std::function<bool(std::string&)>& attach_gui) {
  error.clear();
  // System registration determines success; INI only mirrors the last
  // successfully applied preference. Unsupported builds never touch services.
  if (!SupportsServiceAutostart()) {
    if (enabled) {
      error = "Unattended startup requires the installed Release build";
      return -1;
    }
  } else if (attach_gui || !ServiceAutostartMatches(enabled)) {
    if (!SetServiceAutostart(enabled, error, attach_gui)) {
      LOG_ERROR("Cannot configure autostart: {}", error);
      return -1;
    }
  }
  enable_autostart_ = enabled;
  ini_->SetBoolValue(section_, "enable_autostart", enabled);
  // Keep both in-memory copies even if the file is temporarily unwritable,
  // so a later settings save can persist them. Never roll back the service.
  CommitIni(true);
  return 0;
}
#endif

int ConfigCenter::SetAutostart(bool enabled) {
#ifdef _WIN32
  std::string error;
  return SetAutostart(enabled, error);
#else
  const auto configure = [](bool value) {
    return value ? EnableAutostart("CrossDesk") : DisableAutostart("CrossDesk");
  };
#if defined(__linux__) && !defined(__OHOS__)
  platform::AutostartEntry entry;
  if (!entry.Read("CrossDesk")) return -1;
  const bool previous = entry.Enabled();
  const auto restore = [&] { return entry.Restore("CrossDesk"); };
  const auto migrate = [&] { return entry.Migrate("CrossDesk"); };
#else
  const bool previous = IsAutostartEnabled("CrossDesk");
  const auto restore = [&] { return configure(previous); };
#ifdef __APPLE__
  const auto migrate = [] { return platform::MigrateLegacyAutostart("CrossDesk"); };
#endif
#endif
#if defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  if (enabled && previous && !migrate()) {
    LOG_ERROR("Failed to migrate the existing autostart entry");
    return -1;
  }
#endif
  if (enabled != previous && !configure(enabled)) {
    LOG_ERROR("Cannot configure autostart");
    return -1;
  }
  if (StoreValues({{"enable_autostart", enabled ? "true" : "false"},
                   {"autostart_tray_migrated", "true"}}) != 0) {
    if (enabled != previous && !restore())
      LOG_ERROR("Cannot restore autostart");
    return -1;
  }
#if defined(__linux__) && !defined(__OHOS__)
  if (enabled != previous && !platform::SetX11LoginAutostart(enabled)) {
    LOG_ERROR("Could not configure X11 login access");
    if (!restore() ||
        StoreValues({{"enable_autostart", previous ? "true" : "false"}}) != 0)
      LOG_ERROR("Cannot restore autostart after login service setup failed");
    return -1;
  }
#endif
  enable_autostart_ = enabled;
  return 0;
#endif
}

int ConfigCenter::SetDaemon(bool enabled) {
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  const bool previous = enable_daemon_;
#endif
  if (StoreValues({{"enable_daemon", enabled ? "true" : "false"}}) != 0) return -1;
  enable_daemon_ = enabled;
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  std::string error;
#ifdef _WIN32
  auto& daemon = platform::WindowsRuntimeDaemon::Instance();
#elif defined(__APPLE__)
  auto& daemon = platform::MacRuntimeDaemon::Instance();
#else
  auto& daemon = platform::LinuxRuntimeDaemon::Instance();
#endif
  if (!daemon.SetEnabled(enabled, error)) {
    LOG_ERROR("Cannot apply daemon setting: {}", error);
    if (StoreValues({{"enable_daemon", previous ? "true" : "false"}}) == 0) {
      enable_daemon_ = previous;
    } else {
      LOG_ERROR("Cannot restore daemon preference after startup failure");
    }
    return -1;
  }
#endif
  return 0;
}

int ConfigCenter::SetPrivacyScreen(bool enable_privacy_screen) {
  const bool previous = enable_privacy_screen_.load();
  if (previous == enable_privacy_screen) return 0;
  ini_->SetBoolValue(section_, "enable_privacy_screen", enable_privacy_screen);
  if (CommitIni() < 0) {
    ini_->SetBoolValue(section_, "enable_privacy_screen", previous);
    LOG_ERROR("Failed to save automatic privacy screen preference");
    return -1;
  }
  // RTC callbacks read only the value committed by the settings thread.
  enable_privacy_screen_.store(enable_privacy_screen);
  LOG_INFO("Privacy screen on incoming connection: {}", enable_privacy_screen);
  return 0;
}

int ConfigCenter::SetPrivacyLocalUnlock(bool allowed) {
  if (privacy_local_unlock_allowed_.load() == allowed) return 0;
  if (StoreValues({{"privacy_local_unlock_allowed", allowed ? "true" : "false"}}) != 0)
    return -1;
  privacy_local_unlock_allowed_.store(allowed);
  return 0;
}

bool ConfigCenter::IsPrivacyLocalUnlockAllowed() const {
  return privacy_local_unlock_allowed_.load();
}

#ifdef __APPLE__
int ConfigCenter::SetAutoVirtualDisplay(bool enabled) {
  if (auto_virtual_display_.load() == enabled) return 0;
  if (StoreValues({{"auto_virtual_display", enabled ? "true" : "false"}}) != 0) return -1;
  auto_virtual_display_.store(enabled);
  return 0;
}

int ConfigCenter::SetMacosImmersiveFullscreen(bool enabled) {
  if (macos_immersive_fullscreen_.load() == enabled) return 0;
  if (StoreValues({{"macos_immersive_fullscreen", enabled ? "true" : "false"}}) != 0) return -1;
  macos_immersive_fullscreen_.store(enabled);
  return 0;
}
#endif

#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
int ConfigCenter::SetPrivacyScreenMode(PrivacyScreenMode mode) {
  if (GetPrivacyScreenMode() == mode) return 0;
  if (!IsPrivacyScreenModeSupported(mode)) return -1;
  if (StoreValues({{"privacy_black_screen", mode == PrivacyScreenMode::black ? "true" : "false"},
                   {"privacy_display_off", mode == PrivacyScreenMode::display_off ? "true" : "false"}}) != 0)
    return -1;
  privacy_screen_mode_.store(mode);
  return 0;
}
#endif

int ConfigCenter::SetTrustedDevicesOnly(bool enabled) {
  if (StoreValues({{"trusted_devices_only", enabled ? "true" : "false"}}) != 0) return -1;
  trusted_devices_only_.store(enabled);
  return 0;
}
bool ConfigCenter::IsTrustedDevicesOnly() const { return trusted_devices_only_.load(); }

int ConfigCenter::SetAutoSwitchMicrophoneInput(bool enabled) {
  if (AutoSwitchMicrophoneInput() == enabled) return 0;
  if (StoreValues({{"auto_switch_microphone_input", enabled ? "true" : "false"}}) != 0)
    return -1;
  auto_switch_microphone_input_.store(enabled);
  return 0;
}

int ConfigCenter::SetMuteLocalAudio(bool enabled) {
  if (mute_local_audio_.load() == enabled) return 0;
  if (StoreValues({{"mute_local_audio", enabled ? "true" : "false"}}) != 0) return -1;
  mute_local_audio_.store(enabled);
  return 0;
}

#ifdef _WIN32
int ConfigCenter::SetCaptureAllAudioOutputs(bool enabled) {
  if (capture_all_audio_outputs_.load() == enabled) return 0;
  if (StoreValues({{"capture_all_audio_outputs", enabled ? "true" : "false"}}) != 0) return -1;
  capture_all_audio_outputs_.store(enabled);
  return 0;
}
#endif

int ConfigCenter::SetLockOnDisconnect(bool enabled) {
  if (StoreValues({{"lock_on_disconnect", enabled ? "true" : "false"}}) != 0)
    return -1;
  lock_on_disconnect_.store(enabled);
  return 0;
}

bool ConfigCenter::IsLockOnDisconnect() const {
  return lock_on_disconnect_.load();
}

int ConfigCenter::SetKeepAwakeMode(KeepAwakeMode mode) {
  if (static_cast<unsigned>(mode) >= kKeepAwakeNames.size()) return -1;
  if (mode == GetKeepAwakeMode()) return 0;
  if (StoreValues({{"keep_awake", KeepAwakeName(mode)}}) != 0) return -1;
  keep_awake_ = mode;
  return 0;
}

int ConfigCenter::SetSaveRemotePreviews(bool enabled) {
  if (StoreValues({{"save_remote_previews", enabled ? "true" : "false"}}) != 0) {
    return -1;
  }
  save_remote_previews_.store(enabled);
  return 0;
}

bool ConfigCenter::IsSaveRemotePreviews() const {
  return save_remote_previews_.load();
}

int ConfigCenter::SetPauseVideoWhenMinimized(bool enabled) {
  if (StoreValues({{"pause_video_when_minimized", enabled ? "true" : "false"}}) != 0) {
    return -1;
  }
  pause_video_when_minimized_.store(enabled);
  return 0;
}

bool ConfigCenter::IsPauseVideoWhenMinimized() const {
  return pause_video_when_minimized_.load();
}

int ConfigCenter::SetClipboardSyncEnabled(bool enabled) {
  if (IsClipboardSyncEnabled() == enabled) return 0;
  if (StoreValues({{"clipboard_sync_enabled", enabled ? "true" : "false"}}) != 0) return -1;
  clipboard_sync_enabled_.store(enabled);
  return 0;
}

bool ConfigCenter::IsDeviceClipboardSyncEnabled(const std::string& device) const {
  return ini_->clipboard_disabled_devices.count(device) == 0;
}

int ConfigCenter::SetDeviceClipboardSyncEnabled(const std::string& device, bool enabled) {
  if (device.empty()) return -1;
  if (enabled == IsDeviceClipboardSyncEnabled(device)) return 0;
  auto disabled = ini_->clipboard_disabled_devices;
  if (enabled) disabled.erase(device);
  else disabled.insert(device);
  if (StoreValues({{"clipboard_disabled_devices", nlohmann::json(disabled).dump()}}) != 0)
    return -1;
  ini_->clipboard_disabled_devices = std::move(disabled);
  return 0;
}

std::optional<std::string> ConfigCenter::KeyboardMapping(const std::string& scope) const {
  std::lock_guard lock(ini_->mapping_mutex);
  const auto it = ini_->keyboard_mappings.find(scope);
  if (it == ini_->keyboard_mappings.end()) return std::nullopt;
  return it->second;
}

int ConfigCenter::SetKeyboardMapping(const std::string& scope, std::optional<std::string> profile) {
  std::lock_guard lock(ini_->mapping_mutex);
  auto next = ini_->keyboard_mappings;
  if (profile) next[scope] = *profile;
  else next.erase(scope);
  if (StoreValues({{"keyboard_mappings", nlohmann::json(next).dump()}}) != 0) return -1;
  ini_->keyboard_mappings = std::move(next);
  return 0;
}

int ConfigCenter::SetSwapMacosCtrlCmd(bool enabled) {
  if (swap_macos_ctrl_cmd_.load() == enabled) return 0;
  if (StoreValues({{"swap_macos_ctrl_cmd", enabled ? "true" : "false"}}) != 0) {
    return -1;
  }
  swap_macos_ctrl_cmd_.store(enabled);
  return 0;
}

int ConfigCenter::SetLocalShortcuts(const shortcuts::Settings& settings) {
  if (local_shortcuts_ == settings) return 0;
  const auto& values = settings.bindings;
  for (int i = 0; i < shortcuts::Count; ++i)
    if (!shortcuts::Valid(static_cast<shortcuts::Action>(i), values[i])) return -1;
  if (shortcuts::Conflict(settings.Active()) ||
      StoreValues({{"shortcut_fullscreen", std::to_string(values[shortcuts::Fullscreen])},
                   {"shortcut_exit_game", std::to_string(values[shortcuts::ExitGame])},
                   {"shortcut_release_gallery", std::to_string(values[shortcuts::ReleaseGallery])},
                   {"shortcut_previous_tab", std::to_string(values[shortcuts::PreviousTab])},
                   {"shortcut_next_tab", std::to_string(values[shortcuts::NextTab])},
                   {"shortcut_toggle_window", std::to_string(values[shortcuts::ToggleWindow])},
                   {"shortcut_privacy_unlock", std::to_string(values[shortcuts::PrivacyUnlock])},
                   {"shortcut_cycle_cursor", std::to_string(values[shortcuts::CycleCursor])},
                   {"shortcut_disabled_mask", std::to_string(settings.disabled.to_ulong())}}) != 0)
    return -1;
  local_shortcuts_ = settings;
  return 0;
}

#ifdef _WIN32
int ConfigCenter::SetGlobalKeyboardHook(bool enabled) {
  if (IsGlobalKeyboardHookEnabled() == enabled) return 0;
  if (StoreValues({{"global_keyboard_hook", enabled ? "true" : "false"}}) != 0)
    return -1;
  global_keyboard_hook_.store(enabled);
  return 0;
}
#endif

bool ConfigCenter::IsWheelInverted(const std::string& device) const {
  return ini_->inverted_wheel_devices.count(device) != 0;
}

int ConfigCenter::SetWheelInverted(const std::string& device, bool inverted) {
  if (device.empty()) return -1;
  if (inverted == IsWheelInverted(device)) return 0;
  auto devices = ini_->inverted_wheel_devices;
  if (inverted) devices.insert(device);
  else devices.erase(device);
  if (StoreValues({{"inverted_wheel_devices", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  ini_->inverted_wheel_devices = std::move(devices);
  return 0;
}

int ConfigCenter::GetWheelSensitivityPercent(const std::string& device) const {
  const auto found = device_wheel_sensitivity_.find(device);
  return found == device_wheel_sensitivity_.end() ? legacy_wheel_sensitivity_percent_
                                                 : found->second;
}

int ConfigCenter::SetInputSensitivity(const std::string& device,
                                     int mouse_percent, int wheel_percent) {
  if (device.empty() || !IsValidInputSensitivity(mouse_percent) ||
      !IsValidInputSensitivity(wheel_percent)) return -1;

  const auto mouse = std::make_pair("mouse_sensitivity_percent", std::to_string(mouse_percent));
  if (wheel_percent != GetWheelSensitivityPercent(device)) {
    auto devices = device_wheel_sensitivity_;
    devices[device] = wheel_percent;
    if (StoreValues({mouse, {"device_wheel_sensitivity", nlohmann::json(devices).dump()}}) != 0)
      return -1;
    device_wheel_sensitivity_ = std::move(devices);
  } else if (mouse_percent != GetMouseSensitivityPercent() && StoreValues({mouse}) != 0) {
    return -1;
  }
  mouse_sensitivity_percent_.store(mouse_percent);
  return 0;
}

std::optional<ConfigCenter::StreamWindowSize> ConfigCenter::GetStreamWindowSize(
    const std::string& device) const {
  const auto& sizes = ini_->stream_window_sizes;
  const auto it = sizes.find(device);
  if (it == sizes.end() || !it->is_array() || it->size() != 2 ||
      !(*it)[0].is_number_integer() || !(*it)[1].is_number_integer())
    return std::nullopt;
  const auto width = (*it)[0].get<std::int64_t>();
  const auto height = (*it)[1].get<std::int64_t>();
  if (!ValidStreamWindowSize(width, height)) return std::nullopt;
  return StreamWindowSize{static_cast<int>(width), static_cast<int>(height)};
}

int ConfigCenter::SetStreamWindowSize(const std::string& device, StreamWindowSize size) {
  if (device.empty() || !ValidStreamWindowSize(size.width, size.height)) return -1;
  if (GetStreamWindowSize(device) == size) return 0;
  auto sizes = ini_->stream_window_sizes;
  sizes[device] = {size.width, size.height};
  if (StoreValues({{"device_stream_window_sizes", sizes.dump()}}) != 0) return -1;
  ini_->stream_window_sizes = std::move(sizes);
  return 0;
}

int ConfigCenter::SetPortableServicePromptSuppressed(bool suppressed) {
  portable_service_prompt_suppressed_ = suppressed;
  ini_->SetBoolValue(section_, "portable_service_prompt_suppressed",
                    portable_service_prompt_suppressed_);
  SI_Error rc = CommitIni();
  if (rc < 0) {
    return -1;
  }

  return 0;
}

int ConfigCenter::SetUpdatePreferences(bool download, bool install) {
  if (auto_download_updates_ == download && auto_install_updates_ == install) return 0;
  if (StoreValues({{"auto_download_updates", download ? "true" : "false"},
                   {"auto_install_updates", install ? "true" : "false"}}) != 0)
    return -1;
  auto_download_updates_ = download;
  auto_install_updates_ = install;
  return 0;
}

int ConfigCenter::SetLastPresentedRelease(const std::string& version) {
  if (version.empty() ||
      StoreValues({{"last_presented_release", version}}) != 0) {
    return -1;
  }
  last_presented_release_ = version;
  return 0;
}

// getters

SlintBackendPreference ConfigCenter::GetSlintBackend() const {
  return ini_->slint_backend;
}

ConfigCenter::LANGUAGE ConfigCenter::GetLanguage() const { return language_; }

ConfigCenter::CONNECTION_MODE ConfigCenter::GetConnectionMode() const {
  if (ip_direct_only_) return CONNECTION_MODE::DIRECT_IP;
  return enable_ip_direct_ ? connection_mode_ : CONNECTION_MODE::DEVICE_ID;
}

bool ConfigCenter::IsIpDirectEnabled() const {
  // Keep LAN available until the Windows host acknowledges leaving IP-only.
  return ip_direct_only_ || enable_ip_direct_;
}

ConfigCenter::VIDEO_ENCODE_FORMAT ConfigCenter::GetVideoEncodeFormat() const {
  return video_encode_format_;
}

int ConfigCenter::GetVideoEncodeFormatIndex() const {
  return static_cast<int>(std::find(kVideoEncodeFormats.begin(), kVideoEncodeFormats.end(),
                                    video_encode_format_) - kVideoEncodeFormats.begin());
}

MiniRtcVideoCodec ConfigCenter::GetPreferredVideoCodec() const {
  switch (video_encode_format_) {
    case VIDEO_ENCODE_FORMAT::H264: return MiniRtcVideoCodecH264Only;
    case VIDEO_ENCODE_FORMAT::AV1: return MiniRtcVideoCodecAV1;
    case VIDEO_ENCODE_FORMAT::H265: return MiniRtcVideoCodecH265;
  }
#ifdef CROSSDESK_WIN7
  return MiniRtcVideoCodecH264Only;
#else
  return MiniRtcVideoCodecH265;
#endif
}

ConfigCenter::TURN_MODE ConfigCenter::GetTurnMode() const {
  return turn_mode_;
}

int ConfigCenter::GetDirectStartBitrateBps() const {
  return direct_start_bitrate_bps_;
}

int ConfigCenter::GetRelayStartBitrateBps() const {
  return relay_start_bitrate_bps_;
}

bool ConfigCenter::IsReceiverPaddingProbingDisabled() const {
  return disable_receiver_padding_probing_;
}

bool ConfigCenter::IsForceRelay() const {
  return MiniRtcIsRelayOnly(static_cast<MiniRtcTurnMode>(turn_mode_));
}

bool ConfigCenter::IsEnableSrtp() const { return true; }

std::string ConfigCenter::GetSignalServerHost() const {
  return signal_server_host_;
}

int ConfigCenter::GetSignalServerPort() const { return signal_server_port_; }

std::string ConfigCenter::GetDefaultServerHost() const {
  return signal_server_host_default_;
}

int ConfigCenter::GetDefaultSignalServerPort() const {
  return server_port_default_;
}

bool ConfigCenter::IsSelfHosted() const { return enable_self_hosted_; }

bool ConfigCenter::IsEnableAutostart() const {
#ifdef _WIN32
  return IsServiceAutostartEnabled();
#elif defined(__linux__) && !defined(__OHOS__)
  // Uninstalling or desktop startup settings can remove the registration while
  // leaving config.ini intact. Report the actual entry, not the saved intent.
  return IsAutostartEnabled("CrossDesk");
#else
  return enable_autostart_;
#endif
}

bool ConfigCenter::IsEnableDaemon() const { return enable_daemon_; }

bool ConfigCenter::IsEnablePrivacyScreen() const {
  return enable_privacy_screen_.load();
}

bool ConfigCenter::IsPortableServicePromptSuppressed() const {
  return portable_service_prompt_suppressed_;
}

std::string ConfigCenter::GetLastPresentedRelease() const {
  return last_presented_release_;
}

int ConfigCenter::SetConfirmFileTransferClose(bool enabled) {
  if (confirm_file_transfer_close_ == enabled) return 0;
  if (StoreValues({{"confirm_file_transfer_close", enabled ? "true" : "false"}}) != 0)
    return -1;
  confirm_file_transfer_close_ = enabled;
  return 0;
}

int ConfigCenter::SetFileTransferSavePath(const std::string& path) {
  if (path.size() >= 512 || std::any_of(path.begin(), path.end(), [](unsigned char c) { return c < 32 || c == 127; })) return -1;
  std::lock_guard<std::mutex> lock(file_path_mutex_);
  if (StoreValues({{"file_transfer_save_path", path}}) != 0) return -1;
  file_transfer_save_path_ = path;
  return 0;
}

std::string ConfigCenter::GetFileTransferSavePath() const {
  std::lock_guard<std::mutex> lock(file_path_mutex_);
  return file_transfer_save_path_;
}
}  // namespace crossdesk
