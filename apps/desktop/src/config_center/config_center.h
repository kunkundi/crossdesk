/*
 * @Author: DI JUNKUN
 * @Date: 2024-05-29
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CONFIG_CENTER_H_
#define _CONFIG_CENTER_H_

#include <minirtc.h>

#include <array>
#include <atomic>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <string>
#include <vector>

#include "keep_awake_mode.h"
#include "proxy_settings.h"
#include "network/https_proxy.h"
#include "platform/common/input/local_shortcuts.h"
#include "privacy/privacy_screen_mode.h"
#include "slint_backend_preference.h"
#include "theme_preference.h"

namespace crossdesk {

// An empty address denotes the built-in public service. Names are local labels.
struct SignalServer {
  std::string name;
  std::string host;
  int port = 0;

  bool Public() const { return host.empty(); }
  std::string Key() const;
  static std::optional<SignalServer> Parse(const std::string& address, int port,
                                           std::string name = {});
  bool operator==(const SignalServer& other) const {
    return host == other.host && port == other.port && name == other.name;
  }
  bool operator!=(const SignalServer& other) const { return !(*this == other); }
};

class ConfigCenter {
 public:
  enum class LANGUAGE {
    CHINESE = 0, ENGLISH = 1, RUSSIAN = 2, TRADITIONAL_CHINESE = 3,
    JAPANESE = 4, KOREAN = 5, GERMAN = 6, FRENCH = 7, SPANISH = 8,
    BRAZILIAN_PORTUGUESE = 9, TURKISH = 10, HEBREW = 11, VIETNAMESE = 12,
    ARABIC = 13, SYSTEM = 14
  };
  // config.ini and numeric console commands reserve 10 for "follow system".
  static constexpr int kSystemLanguageSetting = 10;
  static LANGUAGE LanguageFromSetting(long value);
  static int LanguageSettingValue(LANGUAGE language);
  enum class CONNECTION_MODE { DEVICE_ID = 0, DIRECT_IP = 1 };
  // Persisted values. Zero was the combined H.264/H.265 option.
  enum class VIDEO_ENCODE_FORMAT { H264 = 3, H265 = 2, AV1 = 1 };
  // Display order shared by the desktop and console settings.
  static constexpr std::array kVideoEncodeFormats{
      VIDEO_ENCODE_FORMAT::H264, VIDEO_ENCODE_FORMAT::H265, VIDEO_ENCODE_FORMAT::AV1};
  enum class TURN_MODE {
    DISABLED = MiniRtcTurnDisabled,
    AUTO_UDP_TCP = MiniRtcTurnAutoUdpTcp,
    FORCE_UDP = MiniRtcTurnForceUdp,
    FORCE_TCP = MiniRtcTurnForceTcp,
    FORCE_UDP_TCP = MiniRtcTurnForceUdpTcp
  };
  // Both the script interface and the interactive console use these names.
  static constexpr std::array kTurnModeNames{"off", "auto", "udp", "tcp", "relay"};
  static std::optional<TURN_MODE> ParseTurnMode(const std::string& name) {
    for (std::size_t i = 0; i < kTurnModeNames.size(); ++i) {
      if (name == kTurnModeNames[i]) return static_cast<TURN_MODE>(i);
    }
    return std::nullopt;
  }

 public:
  enum class LoadMode { RepairFile, ReadOnly };
  explicit ConfigCenter(const std::filesystem::path& config_path = "config.ini",
                        LoadMode mode = LoadMode::RepairFile);
  ~ConfigCenter();

  struct StreamWindowSize {
    int width;
    int height;
    bool operator==(const StreamWindowSize& other) const {
      return width == other.width && height == other.height;
    }
  };

  // write config
  int SetLanguage(LANGUAGE language);
  int SetSlintBackend(SlintBackendPreference backend);
  int SetThemePreference(ThemePreference theme);
  int SetConnectionMode(CONNECTION_MODE mode);
  int SetNetworkAccess(bool enable_ip, bool ip_only);
  // The Windows transport host stores this even though it has no LAN listener.
  int SetDesktopRealtimeRateControl(bool enabled);
  int SetVideoEncodeFormat(VIDEO_ENCODE_FORMAT video_encode_format);
  int SetTurnMode(TURN_MODE turn_mode);
  int SetForceRelay(bool force_relay);
  int SetRoughtimeEnabled(bool enabled);
  bool IsRoughtimeEnabled() const { return roughtime_enabled_.load(); }
  int SetServerHost(const std::string& signal_server_host);
  int SetServerPort(int signal_server_port);
  static std::optional<std::string> NormalizeSignalingProxy(const std::string& proxy);
  static std::optional<std::string> NormalizeNetworkProxy(const std::string& proxy);
  ProxySettings GetProxySettings() const;
#ifdef _WIN32
  bool RestoreNetworkFromHostConfig(const std::string& snapshot);
#endif
  HttpProxyRoute GetUpdateProxy() const;
  int SetProxySettings(ProxySettings draft, const std::optional<std::string>& new_password = {});
  bool GetProxyPassword(const ProxySettings& proxy, std::string& password) const;
  MiniRtcPeerPtr* CreateIdPeer(const MiniRtcParams* params, const char* log, MiniRtcVideoCodec codec,
                                 std::optional<bool> self_hosted = {}) const;
  SignalServer ActiveServer() const;
  const std::vector<SignalServer>& SavedServers() const { return saved_servers_; }
  bool ServerListValid() const { return server_list_valid_; }
  bool SaveServers(const std::vector<SignalServer>& servers);
  bool SelectServer(const SignalServer& server, const std::function<bool()>& publish = {});
  int SetSignalingProxy(const std::string& proxy);
  int SetServerEndpoint(const std::string& address, int port);
  int SetSelfHosted(bool enable_self_hosted);
#if defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  bool MigrateAutostart();
  static bool MigrateAutostartFromFile(const std::string& config_path,
                                       bool client_running);
#endif
  int SetAutostart(bool enabled);
#ifdef _WIN32
  int SetAutostart(bool enabled, std::string& error,
                   const std::function<bool(std::string&)>& attach_gui = {});
#endif
  int SetDaemon(bool enable_daemon);
  int SetPrivacyScreen(bool enable_privacy_screen);
  int SetPrivacyLocalUnlock(bool allowed);
#ifdef __APPLE__
  int SetAutoVirtualDisplay(bool enabled);
  bool IsAutoVirtualDisplay() const { return auto_virtual_display_.load(); }
  int SetMacosImmersiveFullscreen(bool enabled);
  bool IsMacosImmersiveFullscreenEnabled() const { return macos_immersive_fullscreen_.load(); }
#endif
  int SetMuteLocalAudio(bool enabled);
  bool IsMuteLocalAudio() const { return mute_local_audio_.load(); }
  int SetAutoSwitchMicrophoneInput(bool enabled);
  bool AutoSwitchMicrophoneInput() const { return auto_switch_microphone_input_.load(); }
#ifdef _WIN32
  int SetCaptureAllAudioOutputs(bool enabled);
  bool IsCaptureAllAudioOutputsEnabled() const { return capture_all_audio_outputs_.load(); }
#endif
  int SetLockOnDisconnect(bool enabled);
  int SetKeepAwakeMode(KeepAwakeMode mode);
  int SetTrustedDevicesOnly(bool enabled);
  int SetSaveRemotePreviews(bool enabled);
  int SetPauseVideoWhenMinimized(bool enabled);
  int SetClipboardSyncEnabled(bool enabled);
  int SetDeviceClipboardSyncEnabled(const std::string& device, bool enabled);
  int SetWheelInverted(const std::string& device, bool inverted);
  std::optional<std::string> KeyboardMapping(const std::string& scope) const;
  int SetKeyboardMapping(const std::string& scope, std::optional<std::string> profile);
  int SetSwapMacosCtrlCmd(bool enabled);
  const shortcuts::Settings& LocalShortcutSettings() const { return local_shortcuts_; }
  shortcuts::Bindings LocalShortcuts() const { return local_shortcuts_.Active(); }
  int SetLocalShortcuts(const shortcuts::Settings& settings);
#ifdef _WIN32
  int SetGlobalKeyboardHook(bool enabled);
  bool IsGlobalKeyboardHookEnabled() const { return global_keyboard_hook_.load(); }
#endif
  int SetInputSensitivity(const std::string& device, int mouse_percent, int wheel_percent);
  int SetStreamWindowSize(const std::string& device, StreamWindowSize size);
  int SetPortableServicePromptSuppressed(bool suppressed);
  int SetLastPresentedRelease(const std::string& version);
  int SetUpdatePreferences(bool download, bool install);
  int SetFileTransferSavePath(const std::string& path);
  int SetConfirmFileTransferClose(bool enabled);

  // read config

  LANGUAGE GetLanguage() const;
  SlintBackendPreference GetSlintBackend() const;
  ThemePreference GetThemePreference() const { return theme_preference_.load(); }
  CONNECTION_MODE GetConnectionMode() const;
  bool IsIpDirectEnabled() const;
  bool IsIpDirectOnly() const { return ip_direct_only_.load(); }
  VIDEO_ENCODE_FORMAT GetVideoEncodeFormat() const;
  int GetVideoEncodeFormatIndex() const;
  MiniRtcVideoCodec GetPreferredVideoCodec() const;
  bool IsDesktopRealtimeRateControlEnabled() const { return desktop_realtime_rate_control_.load(); }
  MiniRtcDesktopEncodingMode GetDesktopEncodingMode() const {
    return IsDesktopRealtimeRateControlEnabled() ? MiniRtcDesktopEncodingModeLowLoad
                                                : MiniRtcDesktopEncodingModeEncoderDefault;
  }
  TURN_MODE GetTurnMode() const;
  int GetDirectStartBitrateBps() const;
  int GetRelayStartBitrateBps() const;
  struct StartingBitrateCorrection {
    std::string key;
    std::string entered;
    int fallback_bps;
  };
  std::vector<StartingBitrateCorrection> TakeInvalidStartingBitrates();
  bool IsReceiverPaddingProbingDisabled() const;
  bool IsForceRelay() const;
  bool IsEnableSrtp() const;
  std::string GetSignalingProxy() const { auto p = GetProxySettings(); return p.mode == ProxyMode::SignalingOnly ? p.url : ""; }
  bool HasValidSignalingProxy() const { return ValidProxySettings(GetProxySettings()); }
  std::string GetSignalServerHost() const;
  int GetSignalServerPort() const;
  std::string GetDefaultServerHost() const;
  int GetDefaultSignalServerPort() const;
  static int PublicProxySignalPort();
  bool IsSelfHosted() const;
  bool IsEnableAutostart() const;
  bool IsEnableDaemon() const;
  bool IsEnablePrivacyScreen() const;
  bool IsPrivacyLocalUnlockAllowed() const;
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  int SetPrivacyScreenMode(PrivacyScreenMode mode);
  PrivacyScreenMode GetPrivacyScreenMode() const { return privacy_screen_mode_.load(); }
#else
  static constexpr PrivacyScreenMode GetPrivacyScreenMode() { return PrivacyScreenMode::black; }
#endif
  bool IsLockOnDisconnect() const;
  KeepAwakeMode GetKeepAwakeMode() const { return keep_awake_.load(); }
  bool IsTrustedDevicesOnly() const;
  bool IsSaveRemotePreviews() const;
  bool IsPauseVideoWhenMinimized() const;
  // Legacy default for DeskHub and devices without a toolbar preference.
  bool UseRemoteCursor() const { return use_remote_cursor_.load(); }
  bool IsClipboardSyncEnabled() const { return clipboard_sync_enabled_.load(); }
  bool IsDeviceClipboardSyncEnabled(const std::string& device) const;
  bool IsSwapMacosCtrlCmd() const { return swap_macos_ctrl_cmd_.load(); }
  int GetMouseSensitivityPercent() const { return mouse_sensitivity_percent_.load(); }
  int GetWheelSensitivityPercent(const std::string& device) const;
  bool IsWheelInverted(const std::string& device) const;
  std::optional<StreamWindowSize> GetStreamWindowSize(const std::string& device) const;
  bool IsPortableServicePromptSuppressed() const;
  std::string GetLastPresentedRelease() const;
  bool AutoDownloadUpdates() const { return auto_download_updates_; }
  bool AutoInstallUpdates() const { return auto_install_updates_; }
  std::string GetFileTransferSavePath() const;
  bool ConfirmFileTransferClose() const { return confirm_file_transfer_close_; }

  int Load(LoadMode mode = LoadMode::RepairFile);
  int Save();
  // Share host settings with the SYSTEM process, keeping UI preferences local.
  std::string ExportSharedHostConfig(std::optional<bool> ip_only = {},
                                     std::optional<bool> enable_ip = {}) const;
  // The protected machine snapshot is authoritative for the SYSTEM host.
  // The caller must successfully publish it before changing live policy.
  void UsePersistedHostIpPolicy(bool only, std::optional<bool> enable_ip = {}) {
    if (enable_ip) enable_ip_direct_ = *enable_ip;
    ip_direct_only_ = only;
  }
  int MirrorHostIpPolicy(bool only, std::optional<bool> enable_ip = {});
  int ApplySharedHostConfig(const std::string& contents, bool* save_failed = nullptr,
                            bool import_ip_policy = false, bool apply_lan_availability = false,
                            bool allow_server_change = true);

 private:
  int CommitIni(bool warn_only = false);
  int StoreValues(std::initializer_list<std::pair<const char*, std::string>> values);
  mutable std::mutex file_path_mutex_;
  std::filesystem::path config_path_;
  struct IniStorage;
  std::unique_ptr<IniStorage> ini_;
  const char* section_ = "Settings";

  LANGUAGE language_ = LANGUAGE::SYSTEM;
  std::atomic<ThemePreference> theme_preference_{ThemePreference::system};
  CONNECTION_MODE connection_mode_ = CONNECTION_MODE::DEVICE_ID;
  bool enable_ip_direct_ = true;
  std::atomic<bool> ip_direct_only_{false};
  std::atomic<bool> desktop_realtime_rate_control_{true};
#ifdef CROSSDESK_WIN7
  VIDEO_ENCODE_FORMAT video_encode_format_ = VIDEO_ENCODE_FORMAT::H264;
#else
  VIDEO_ENCODE_FORMAT video_encode_format_ = VIDEO_ENCODE_FORMAT::H265;
#endif
  TURN_MODE turn_mode_ = TURN_MODE::AUTO_UDP_TCP;
  static constexpr int kDefaultDirectStartBitrateBps = 2'500'000;
  static constexpr int kDefaultRelayStartBitrateBps = 1'500'000;
  int direct_start_bitrate_bps_ = kDefaultDirectStartBitrateBps;
  int relay_start_bitrate_bps_ = kDefaultRelayStartBitrateBps;
  static constexpr bool kDefaultDisableReceiverPaddingProbing = true;
  bool disable_receiver_padding_probing_ = kDefaultDisableReceiverPaddingProbing;
  mutable std::mutex proxy_mutex_;
  ProxySettings proxy_;
  std::vector<SignalServer> saved_servers_;
  bool server_list_valid_ = true;
  std::string signal_server_host_ = "";
  std::string signal_server_host_default_ = "api.crossdesk.cn";
  int signal_server_port_ = 0;
  int server_port_default_ = 9099;
  bool enable_self_hosted_ = false;
  bool enable_autostart_ = false;
  bool enable_daemon_ = false;
  std::atomic<bool> enable_privacy_screen_{false};
  std::atomic<bool> privacy_local_unlock_allowed_{true};
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  std::atomic<PrivacyScreenMode> privacy_screen_mode_{kDefaultPrivacyScreenMode};
#endif
#ifdef __APPLE__
  std::atomic<bool> auto_virtual_display_{true};
  std::atomic<bool> macos_immersive_fullscreen_{true};
#endif
  std::atomic<bool> mute_local_audio_{false};
  std::atomic<bool> auto_switch_microphone_input_{true};
#ifdef _WIN32
  std::atomic<bool> capture_all_audio_outputs_{false};
#endif
  std::atomic<bool> lock_on_disconnect_{false};
  std::atomic<KeepAwakeMode> keep_awake_{KeepAwakeMode::off};
  std::atomic<bool> roughtime_enabled_{false};
  std::atomic<bool> trusted_devices_only_{false};
  std::atomic<bool> save_remote_previews_{true};
  std::atomic<bool> pause_video_when_minimized_{true};
  std::atomic<bool> use_remote_cursor_{true};
  std::atomic<bool> clipboard_sync_enabled_{true};
  std::atomic<bool> swap_macos_ctrl_cmd_{true};
  shortcuts::Settings local_shortcuts_;
#ifdef _WIN32
  std::atomic<bool> global_keyboard_hook_{true};
#endif
  std::atomic<int> mouse_sensitivity_percent_{100};
  int legacy_wheel_sensitivity_percent_ = 100;
  std::map<std::string, int> device_wheel_sensitivity_;
  bool portable_service_prompt_suppressed_ = false;
  std::string last_presented_release_;
  static constexpr bool kDefaultAutoDownloadUpdates = true;
  bool auto_download_updates_ = kDefaultAutoDownloadUpdates;
  bool auto_install_updates_ = false;
  std::string file_transfer_save_path_ = "";
  bool confirm_file_transfer_close_ = true;
};
}  // namespace crossdesk
#endif
