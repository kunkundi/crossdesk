#include "headless_settings.h"

#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iterator>
#include <optional>

#include "config_center.h"
#include <minirtc.h>
#include "signal_server_settings.h"

namespace crossdesk {
namespace {
std::string Lower(std::string value) {
  for (auto& c : value) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
  return value;
}
std::optional<bool> Boolean(const std::string& value) {
  if (value == "on" || value == "true" || value == "1") return true;
  if (value == "off" || value == "false" || value == "0") return false;
  return std::nullopt;
}
const char* OnOff(bool value) { return value ? "on" : "off"; }
const char* languages[] = {"zh-CN", "en-US", "ru-RU", "zh-Hant", "ja", "ko", "de", "fr", "es", "pt-BR", "system", "tr", "he", "vi"};
constexpr const char* codecs[] = {"h264", "h265", "av1"};
static_assert(std::size(codecs) == ConfigCenter::kVideoEncodeFormats.size());
const char* turn_modes[] = {"off", "auto", "udp", "tcp", "relay"};
}  // namespace

std::vector<ConsoleSetting> GetConsoleSettings(const ConfigCenter& config) {
  const auto language = ConfigCenter::LanguageSettingValue(config.GetLanguage());
  const auto turn = std::clamp(static_cast<int>(config.GetTurnMode()), 0, static_cast<int>(MiniRtcTurnForceUdpTcp));
  return {
      {"language", "console_setting_language", languages[language], "system / zh-CN / en-US / ru-RU / zh-Hant / ja / ko / de / fr / es / pt-BR / tr / he / vi"},
      {"codec", "console_setting_codec", codecs[config.GetVideoEncodeFormatIndex()], "h264 / h265 / av1"},
      {"turn", "console_setting_turn", turn_modes[turn], "off / auto / udp / tcp / relay"},
      {"self_hosted", "console_setting_self_hosted", OnOff(config.IsSelfHosted()), "on / off"},
      {"server_host", "console_setting_host", config.GetSignalServerHost(), "example.com"},
      {"server_port", "console_setting_port", std::to_string(config.GetSignalServerPort()), "1..65535"},
      {"privacy", "console_setting_privacy", OnOff(config.IsEnablePrivacyScreen()), "on / off"},
      {"mute_local_audio", "mute_local_audio", OnOff(config.IsMuteLocalAudio()), "on / off"},
      {"lock_on_disconnect", "lock_on_disconnect", OnOff(config.IsLockOnDisconnect()), "on / off"},
      {"file_path", "console_setting_files", config.GetFileTransferSavePath().empty() ? "default" : config.GetFileTransferSavePath(), "/path/to/directory / default"},
      {"autostart", "console_setting_autostart", OnOff(config.IsEnableAutostart()), "on / off"},
      {"daemon", "console_setting_daemon", OnOff(config.IsEnableDaemon()), "on / off"},
      {"network_proxy", "network_proxy", config.GetProxySettings().Full() ? config.GetProxySettings().url : "off", "http://proxy:8080 / socks5://proxy:1080 / system / off"},
      {"signaling_proxy", "signaling_proxy", config.GetSignalingProxy().empty() ? "off" : config.GetSignalingProxy(), "http://proxy:8080 / off"},
      {"keep_awake", "keep_awake", KeepAwakeName(config.GetKeepAwakeMode()), "off / ac / always"},
  };
}

SettingResult ApplyConsoleSetting(ConfigCenter& config, const std::string& key,
                                  const std::string& input, bool connection_busy) {
  SettingResult result;
  if (key == "capture_method" || key == "fps" || key == "quality") {
    result.message = "console_settings_readonly";
    return result;
  }
  const bool network = key == "codec" || key == "turn" || key == "network_proxy" || key == "signaling_proxy" ||
                       key == "self_hosted" || key == "server_host" || key == "server_port";
  if (network && connection_busy) {
    result.message = "console_settings_busy";
    return result;
  }
  const std::string value = Lower(input);
  int status = -1;
  SettingEffect effect = SettingEffect::immediate;
  const char* message = "console_settings_saved";
  std::string canonical = input;
  std::function<int()> save;
  if (key == "language") {
    // iw הוא הקוד הישן לעברית, ועדיין מופיע בחלק מהמערכות.
    int language = value == "zh" ? 0 : value == "en" ? 1 : value == "ru" ? 2
                 : value == "iw" || value == "he-il" ? 12 : -1;
    if (language < 0) {
      for (int i = 0; i < static_cast<int>(std::size(languages)); ++i) {
        if (value == Lower(languages[i]) || value == std::to_string(i)) {
          language = i;
          break;
        }
      }
    }
    if (language < 0) return result;
    canonical = languages[language];
    save = [&config, language] { return config.SetLanguage(ConfigCenter::LanguageFromSetting(language)); };
  } else if (key == "codec") {
    canonical = value == "h264/h265" ? "h265" : value;
    const auto found = std::find(std::begin(codecs), std::end(codecs), canonical);
    if (found == std::end(codecs)) return result;
    const auto codec = ConfigCenter::kVideoEncodeFormats[found - std::begin(codecs)];
    save = [&config, codec] { return config.SetVideoEncodeFormat(codec); };
  } else if (key == "turn") {
    const auto found = std::find(std::begin(turn_modes), std::end(turn_modes), value);
    if (found == std::end(turn_modes)) return result;
    const int mode = static_cast<int>(found - std::begin(turn_modes));
    canonical = value;
    save = [&config, mode] { return config.SetTurnMode(static_cast<ConfigCenter::TURN_MODE>(mode)); };
  } else if (key == "keep_awake") {
    const auto mode = ParseKeepAwakeMode(value);
    if (!mode) return result;
    canonical = value;
    save = [&config, mode] { return config.SetKeepAwakeMode(*mode); };
  } else if (key == "network_proxy") {
    const ProxyMode mode = value == "off" ? ProxyMode::Off : value == "system" ? ProxyMode::System : ProxyMode::Manual;
    const auto url = mode == ProxyMode::System ? FixedSystemProxy() :
        ConfigCenter::NormalizeNetworkProxy(mode == ProxyMode::Off ? "" : input);
    if (!url || (mode != ProxyMode::Off && url->empty())) return {false, SettingEffect::none, "network_proxy_invalid"};
    save = [&config, mode, url] { return config.SetProxySettings({mode, *url}); };
  } else if (key == "signaling_proxy") {
    const auto proxy = ConfigCenter::NormalizeSignalingProxy(value == "off" ? "" : input);
    if (!proxy) return {false, SettingEffect::none, "signaling_proxy_invalid"};
    canonical = proxy->empty() ? "off" : *proxy;
    save = [&config, proxy] { return config.SetSignalingProxy(*proxy); };
  } else if (key == "server_host") {
    MiniRtcSignalServerAddress address{};
    if (MiniRtcParseSignalServerAddress(input.data(), input.size(), &address) != 0) return result;
    save = [&] { return config.SetServerHost(input); };
  } else if (key == "server_port") {
    int port = 0;
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), port);
    if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size() || port < 1 || port > 65535) return result;
    canonical = std::to_string(port);
    save = [&config, port] { return config.SetServerPort(port); };
  } else if (key == "file_path") {
    std::string path = input == "default" ? "" : input;
    if (path.compare(0, 2, "~/") == 0 && std::getenv("HOME")) path.replace(0, 1, std::getenv("HOME"));
    std::error_code error;
    if (!path.empty() && (path.size() >= 512 || !std::filesystem::path(path).is_absolute() ||
        !std::filesystem::is_directory(path, error) || access(path.c_str(), W_OK | X_OK) != 0 ||
        std::any_of(path.begin(), path.end(), [](unsigned char c) { return c < 32 || c == 127; }))) {
      result.message = "console_settings_path_invalid";
      return result;
    }
    canonical = path.empty() ? "default" : path;
    save = [&config, path] { return config.SetFileTransferSavePath(path); };
    effect = SettingEffect::next_file;
    message = "console_settings_next_file";
  } else {
    const auto boolean = Boolean(value);
    if (!boolean) return result;
    const bool enabled = *boolean;
    canonical = OnOff(enabled);
    if (key == "self_hosted") {
      if (enabled && (config.GetSignalServerHost().empty() || config.GetSignalServerPort() <= 0 || config.GetSignalServerPort() > 65535)) {
        result.message = "console_settings_server_required";
        return result;
      }
      save = [&config, enabled] { return config.SetSelfHosted(enabled); };
    } else if (key == "privacy") {
      save = [&config, enabled] { return config.SetPrivacyScreen(enabled); };
      effect = SettingEffect::next_connection;
      message = "console_settings_next_connection";
    } else if (key == "mute_local_audio") {
      save = [&config, enabled] { return config.SetMuteLocalAudio(enabled); };
    } else if (key == "lock_on_disconnect") {
      save = [&config, enabled] { return config.SetLockOnDisconnect(enabled); };
    } else if (key == "autostart") {
      save = [&config, enabled] { return config.SetAutostart(enabled); };
      effect = SettingEffect::next_login;
      message = "console_settings_autostart";
    } else if (key == "daemon") {
      save = [&config, enabled] { return config.SetDaemon(enabled); };
      effect = SettingEffect::normal_restart;
      message = "console_settings_daemon";
    } else return result;
  }
  for (const auto& setting : GetConsoleSettings(config)) {
    if (key != "autostart" && setting.key == key && setting.value == canonical) {
      return {true, SettingEffect::none, "console_settings_unchanged"};
    }
  }
  const auto previous_route = GetSignalingRoute(config);
  status = save();
  if (status != 0) return {false, SettingEffect::none, "console_settings_save_failed"};
  if (previous_route != GetSignalingRoute(config)) {
    effect = SettingEffect::reconnect;
    message = "console_settings_reconnect";
  } else if (key == "codec" || key == "turn") {
    effect = SettingEffect::next_connection;
    message = "console_settings_next_connection";
  }
  return {true, effect, message};
}
}  // namespace crossdesk
