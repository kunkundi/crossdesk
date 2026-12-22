/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _UI_LOCALIZATION_H_
#define _UI_LOCALIZATION_H_

#include <slint.h>

#include <string>

#include "../../config_center/slint_backend_preference.h"
#include "../../privacy/privacy_screen_mode.h"
#include "crossdesk_ui.h"
#include "localization.h"

namespace crossdesk::ui_localization {

inline slint::SharedString Text(const std::string& value) {
  return slint::SharedString(value);
}

template <typename Component>
void ApplyServerStrings(const Component& component, int language_index) {
  const int language = localization::detail::ClampLanguageIndex(language_index);
  auto& strings = component->template global<ui::ServerStrings>();
  const auto& badge = localization::Literal("被控中 · {0} 台", language);
  const auto count = badge.find("{0}");
  strings.set_controlled_prefix(Text(badge.substr(0, count)));
  strings.set_controlled_suffix(Text(count == std::string::npos ? "" : badge.substr(count + 3)));
  strings.set_heading(Text(localization::server_heading[language]));
  strings.set_connected(Text(localization::server_connected[language]));
  strings.set_send_file(Text(localization::server_send_file[language]));
  strings.set_disconnect(Text(localization::server_disconnect[language]));
  strings.set_disconnect_one(Text(localization::disconnect[language]));
  strings.set_disconnect_all(Text(localization::server_disconnect_all[language]));
  strings.set_confirm_disconnect(Text(localization::server_confirm_disconnect[language]));
  strings.set_cancel(Text(localization::cancel[language]));
}

inline int ApplyMainWindowStrings(
    const slint::ComponentHandle<ui::MainWindow>& window,
    int language_index) {
  const int language =
      localization::detail::ClampLanguageIndex(language_index);
  auto& gallery = window->global<ui::GalleryStrings>();
  gallery.set_language(language);
  const auto& retry = localization::Literal("请在 {0} 秒后重试", language);
  const auto split = retry.find("{0}");
  gallery.set_retry_prefix(Text(retry.substr(0, split)));
  gallery.set_retry_suffix(Text(split == std::string::npos ? "" : retry.substr(split + 3)));
  std::vector<slint::SharedString> literals;
  for (const auto* key : localization::detail::kSlintLiterals)
    literals.push_back(Text(localization::Literal(key, language)));
  gallery.set_texts(std::make_shared<slint::VectorModel<slint::SharedString>>(literals));
  std::vector<slint::SharedString> languages;
  for (const auto& option : localization::GetSupportedLanguages())
    languages.push_back(Text(option.display_name));
  languages.push_back(Text(localization::Literal("跟随系统", language)));
  window->set_language_options(std::make_shared<slint::VectorModel<slint::SharedString>>(languages));
  window->set_theme_options(std::make_shared<slint::VectorModel<slint::SharedString>>(
      std::vector{Text(localization::Literal("跟随系统主题", language)),
                  Text(localization::Literal("亮色", language)),
                  Text(localization::Literal("暗色", language))}));
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  std::vector<slint::SharedString> backends{
      Text(localization::Literal("自动", language)),
      SlintBackendName(SlintBackendPreference::gpu),
      SlintBackendName(SlintBackendPreference::software)};
  window->set_slint_backend_options(std::make_shared<slint::VectorModel<slint::SharedString>>(backends));
#endif
  auto& trust = window->global<ui::TrustStrings>();
  trust.set_pairing_required(Text(localization::trust_pairing_required[language]));
  trust.set_title(Text(localization::Literal("可信设备", language)));
  trust.set_only(Text(localization::Literal("仅允许可信设备控制", language)));
  trust.set_manage(Text(localization::Literal("管理可信设备", language)));
  trust.set_copy(Text(localization::Literal("复制配对信息", language)));
  trust.set_import_title(Text(localization::Literal("添加可信设备", language)));
  trust.set_add(Text(localization::Literal("添加", language)));
  trust.set_placeholder(Text(localization::Literal("粘贴控制端的配对信息", language)));
  trust.set_confirm(Text(localization::Literal("请核对控制端指纹。", language)));
  trust.set_saved(Text(localization::Literal("已信任的设备", language)));
  trust.set_sharing(Text(localization::Literal("本机配对信息", language)));
  trust.set_show_fingerprint(Text(localization::Literal("查看指纹", language)));
  trust.set_hide_fingerprint(Text(localization::Literal("收起指纹", language)));
  trust.set_empty(Text(localization::Literal("暂无可信设备", language)));
  trust.set_candidates(Text(localization::Literal("可添加的已连接设备", language)));
  trust.set_trust(Text(localization::Literal("信任此设备", language)));
  trust.set_remove(Text(localization::Literal("移除信任", language)));
  trust.set_close(Text(localization::message_close[language]));
  auto& feedback = window->global<ui::FeedbackStrings>();
  feedback.set_title(Text(localization::Literal("反馈与建议", language)));
  feedback.set_copy_current(Text(localization::Literal("复制诊断 ID", language)));
  feedback.set_copy_failure(Text(localization::Literal("复制最近故障信息", language)));
  feedback.set_copied(Text(localization::Literal("已复制到剪贴板", language)));
  feedback.set_copy_failed(Text(localization::Literal("复制失败，请重试", language)));
  feedback.set_github(Text(localization::Literal("前往 GitHub 反馈", language)));
  feedback.set_github_hint(Text(localization::Literal("报告问题或提出功能建议。", language)));
  feedback.set_export(Text(localization::Literal("导出诊断日志", language)));
  feedback.set_export_hint(Text(localization::Literal("将 CrossDesk、MiniRTC 日志和基本版本信息保存为 ZIP 文件。", language)));
  feedback.set_exporting(Text(localization::Literal("正在导出…", language)));
  feedback.set_attachment_hint(Text(localization::Literal("请在 GitHub Issue 中附上导出的 ZIP 日志包，便于排查问题。", language)));
  feedback.set_close(Text(localization::message_close[language]));
  auto& strings = window->global<ui::UiStrings>();
  strings.set_built_in_microphone(Text(localization::built_in_microphone[language]));
  strings.set_receive_microphone(Text(localization::receive_microphone[language]));
  strings.set_microphone_setup_description(Text(localization::microphone_setup_description[language]));
  strings.set_microphone_restart_description(Text(localization::microphone_restart_description[language]));
  strings.set_microphone_package_description(Text(localization::microphone_package_description[language]));
  strings.set_system_permissions(Text(localization::system_permissions[language]));
  strings.set_manage_system_permissions(Text(localization::manage_system_permissions[language]));
  strings.set_permission_migration_running(Text(localization::permission_migration_running[language]));
  strings.set_permission_migration_failed(Text(localization::permission_migration_failed[language]));
  strings.set_retry_permission_migration(Text(localization::retry_permission_migration[language]));
  strings.set_permission_later(Text(localization::permission_later[language]));
  strings.set_window_minimize(Text(localization::window_minimize[language]));
  strings.set_window_close(Text(localization::window_close[language]));
  strings.set_save(Text(localization::save[language]));
  strings.set_copyright(Text(localization::copyright_notice[language]));
  strings.set_license(Text(localization::license_notice[language]));
  auto& messages = window->global<ui::MessageStrings>();
  messages.set_messages(Text(localization::messages[language]));
  messages.set_unread(Text(localization::message_unread[language]));
  messages.set_read(Text(localization::message_read[language]));
  messages.set_read_all(Text(localization::message_read_all[language]));
  messages.set_empty(Text(localization::message_empty[language]));
  messages.set_select_message(Text(localization::message_select[language]));
  messages.set_retry(Text(localization::Literal("重试", language)));
  messages.set_loading(Text(localization::message_loading[language]));
  messages.set_read_save_error(Text(localization::message_read_save_error[language]));
  messages.set_close(Text(localization::message_close[language]));
  messages.set_delete_message(Text(localization::message_delete[language]));
  messages.set_delete_title(Text(localization::message_delete_title[language]));
  messages.set_delete_confirmation(Text(localization::message_delete_confirmation[language]));
  messages.set_delete_error(Text(localization::message_delete_error[language]));
  messages.set_cancel(Text(localization::cancel[language]));

  strings.set_local_desktop(Text(localization::local_desktop[language]));
  strings.set_remote_desktop(Text(localization::remote_desktop[language]));
  strings.set_view_only(Text(localization::Literal("仅观看", language)));
  strings.set_recent_connections(
      Text(localization::recent_connections[language]));
  strings.set_local_id(Text(localization::local_id[language]));
  strings.set_device_name(Text(localization::device_name[language]));
  strings.set_remote_id(Text(localization::remote_id[language]));
  strings.set_online(Text(localization::online[language]));
  strings.set_offline(Text(localization::offline[language]));
  strings.set_password(Text(localization::password[language]));
  strings.set_refresh_password(Text(localization::refresh_password[language]));
  strings.set_copied(
      Text(localization::local_id_copied_to_clipboard[language]));
  strings.set_connect(Text(localization::connect[language]));
  strings.set_settings(Text(localization::settings[language]));
  strings.set_about(Text(localization::about[language]));
  strings.set_sponsorship_title(Text(localization::sponsorship_title[language]));
  strings.set_sponsor_via_afdian(Text(localization::sponsor_via_afdian[language]));
  strings.set_ok(Text(localization::ok[language]));
  strings.set_bitrate_warning(Text(localization::Literal(
      "读取本地配置时，以下无效的起始码率已回落到默认值。", language)));
  strings.set_cancel(Text(localization::cancel[language]));
  strings.set_new_password(Text(localization::new_password[language]));
  strings.set_invalid_password(Text(localization::password_format_invalid[language]));
  strings.set_edit_alias(
      Text(localization::input_connection_alias[language]));
  strings.set_delete_connection(
      Text(localization::delete_connection[language]));
  strings.set_confirm_delete(
      Text(localization::confirm_delete_connection[language]));
  strings.set_language(Text(localization::language[language]));
  strings.set_codec(Text(localization::video_encode_format[language]));
  strings.set_theme_mode(Text(localization::Literal("主题模式", language)));
  strings.set_slint_backend(Text(localization::slint_backend[language]));
  strings.set_slint_backend_hint(Text(localization::slint_backend_hint[language]));
  strings.set_desktop_rate_control(Text(localization::desktop_rate_control[language]));
  strings.set_desktop_rate_control_hint(Text(localization::desktop_rate_control_hint[language]));
  strings.set_use_remote_cursor(Text(localization::use_remote_cursor[language]));
  strings.set_clipboard_sync(Text(localization::clipboard_sync[language]));
  strings.set_clipboard_sync_hint(Text(localization::clipboard_sync_hint[language]));
  strings.set_pause_video_when_minimized(
      Text(localization::pause_video_when_minimized[language]));
  strings.set_pause_video_when_minimized_hint(
      Text(localization::pause_video_when_minimized_hint[language]));
  strings.set_roughtime(Text(localization::roughtime[language]));
  strings.set_force_relay(Text(localization::force_relay[language]));
  strings.set_proxy_credential_hint(Text(localization::proxy_credential_hint[language]));
  strings.set_proxy_host_pending(Text(localization::proxy_host_pending[language]));
  strings.set_network_proxy(Text(localization::network_proxy[language]));
  strings.set_proxy_off(Text(localization::proxy_off[language]));
  strings.set_proxy_system(Text(localization::proxy_system[language]));
  strings.set_proxy_manual(Text(localization::proxy_manual[language]));
  strings.set_proxy_legacy(Text(localization::proxy_legacy[language]));
  strings.set_proxy_user(Text(localization::proxy_user[language]));
  strings.set_proxy_password(Text(localization::proxy_password[language]));
  strings.set_proxy_check(Text(localization::proxy_check[language]));
  strings.set_proxy_address(Text(localization::proxy_address[language]));
  strings.set_signaling_proxy_label(Text(localization::signaling_proxy[language]));
  strings.set_signaling_proxy_hint(Text(localization::signaling_proxy_hint[language]));
  strings.set_signal_server_label(Text(localization::signal_server_label[language]));
  strings.set_server_manage(Text(localization::server_manage[language]));
  strings.set_server_name(Text(localization::server_name[language]));
  strings.set_server_add(Text(localization::server_add[language]));
  strings.set_server_remove(Text(localization::server_remove[language]));
  strings.set_server_keep(Text(localization::server_keep[language]));
  strings.set_server_reuse(Text(localization::server_reuse[language]));
  strings.set_self_hosted(
      Text(localization::self_hosted_server_config[language]));
  strings.set_autostart(Text(localization::enable_autostart[language]));
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  strings.set_keep_awake(Text(localization::keep_awake[language]));
  strings.set_keep_awake_hint(Text(localization::keep_awake_hint[language]));
  window->set_keep_awake_options(std::make_shared<slint::VectorModel<slint::SharedString>>(
      std::vector{Text(localization::Literal("未开启", language)),
                  Text(localization::Literal("仅接通电源时", language)),
                  Text(localization::Literal("始终", language))}));
#endif
  strings.set_daemon(Text(localization::enable_daemon[language]));
  strings.set_auto_download_updates(Text(localization::auto_download_updates[language]));
#ifdef _WIN32
  strings.set_auto_download_updates_hint(Text(localization::windows_auto_download_updates_hint[language]));
#else
  strings.set_auto_download_updates_hint(Text(localization::auto_download_updates_hint[language]));
#endif
  strings.set_auto_install_updates(Text(localization::auto_install_updates[language]));
  strings.set_auto_install_updates_hint(Text(localization::auto_install_updates_hint[language]));
  strings.set_save_remote_previews(Text(localization::save_remote_previews[language]));
  strings.set_unknown_platform(Text(localization::unknown_platform[language]));
  strings.set_privacy_local_unlock(Text(localization::privacy_local_unlock[language]));
  strings.set_auto_virtual_display(Text(localization::auto_virtual_display[language]));
  strings.set_immersive_fullscreen(Text(localization::immersive_fullscreen[language]));
  strings.set_immersive_fullscreen_hint(Text(localization::immersive_fullscreen_hint[language]));
#if defined(_WIN32) || defined(__APPLE__)
  strings.set_privacy_mode(Text(localization::Literal("隐私屏模式", language)));
  std::vector<slint::SharedString> privacy_modes;
  std::vector<bool> privacy_modes_enabled;
  for (auto mode : kPrivacyScreenModes) {
    privacy_modes_enabled.push_back(IsPrivacyScreenModeSupported(mode));
    switch (mode) {
      case PrivacyScreenMode::cover:
        privacy_modes.emplace_back(localization::Literal("隐私提示画面", language));
        break;
      case PrivacyScreenMode::black:
        privacy_modes.emplace_back(localization::Literal("纯黑画面", language));
        break;
      case PrivacyScreenMode::display_off:
        privacy_modes.emplace_back(localization::Literal("关闭实体显示器", language));
        break;
    }
  }
  window->set_privacy_mode_options(
      std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(privacy_modes)));
  window->set_privacy_modes_enabled(
      std::make_shared<slint::VectorModel<bool>>(std::move(privacy_modes_enabled)));
#endif
  strings.set_mute_local_audio(Text(localization::mute_local_audio[language]));
  strings.set_capture_all_audio_outputs(Text(localization::capture_all_audio_outputs[language]));
  strings.set_capture_all_audio_outputs_hint(Text(localization::capture_all_audio_outputs_hint[language]));
  strings.set_privacy_on_connect(Text(localization::privacy_on_connect[language]));
  strings.set_lock_on_disconnect(Text(localization::lock_on_disconnect[language]));
  strings.set_file_save_path(
      Text(localization::file_transfer_save_path[language]));
  strings.set_default_desktop(Text(localization::default_desktop[language]));
  strings.set_server_host(
      Text(localization::self_hosted_server_address[language]));
  strings.set_server_port(
      Text(localization::self_hosted_server_port[language]));
  strings.set_version(Text(localization::version[language]));
  strings.set_signal_connected(Text(localization::signal_connected[language]));
  strings.set_signal_checking(Text(localization::signal_checking[language]));
  strings.set_signal_disconnected(
      Text(localization::signal_disconnected[language]));
  strings.set_tls_error(Text(localization::signal_tls_cert_error[language]));
  strings.set_register_device(Text(localization::register_device[language]));
  strings.set_confirm_register_device(Text(localization::confirm_register_device[language]));
  strings.set_identity_rejected(Text(localization::identity_rejected[language]));
  strings.set_signal_reconnect(
      Text(localization::signal_reconnect[language]));
  strings.set_signal_reconnecting(
      Text(localization::signal_reconnecting[language]));
  strings.set_server_upgrading(Text(localization::server_upgrading[language]));
  strings.set_update_available(
      Text(localization::new_version_available[language]));
  strings.set_new_version(Text(localization::new_version[language]));
  strings.set_install_new_version(Text(localization::install_new_version[language]));
  strings.set_check_for_updates(Text(localization::check_for_updates[language]));
  strings.set_checking_for_updates(
      Text(localization::checking_for_updates[language]));
  strings.set_up_to_date(Text(localization::up_to_date[language]));
  strings.set_update_check_failed(
      Text(localization::update_check_failed[language]));
  strings.set_update_check_certificate_error(
      Text(localization::update_check_certificate_error[language]));
  strings.set_release_notes(Text(localization::release_notes[language]));
  strings.set_view_release_notes(Text(localization::view_release_notes[language]));
  strings.set_download(Text(localization::manual_download[language]));
  strings.set_install_update(Text(localization::install_update[language]));
  strings.set_retry_update(Text(localization::retry_update[language]));
  strings.set_update_waiting(Text(localization::update_download_retry[language]));
  strings.set_install_update_confirm(
      Text(localization::install_update_confirm[language]));
  strings.set_input_password(Text(localization::input_password[language]));
  strings.set_reinput_password(Text(localization::reinput_password[language]));
  strings.set_remember_password(
      Text(localization::remember_password[language]));
  strings.set_validate_password(
      Text(localization::validate_password[language]));
  strings.set_request_permissions(
      Text(localization::request_permissions[language]));
  strings.set_permission_required(
      Text(localization::permission_required_message[language]));
  strings.set_screen_recording_permission(
      Text(localization::screen_recording_permission[language]));
  strings.set_accessibility_permission(
      Text(localization::accessibility_permission[language]));
  strings.set_wayland_notice_title(
      Text(localization::wayland_notice_title[language]));
  strings.set_wayland_notice_subtitle(
      Text(localization::wayland_notice_subtitle[language]));
  strings.set_wayland_permission_title(
      Text(localization::wayland_permission_title[language]));
  strings.set_wayland_notice_message(
      Text(localization::wayland_notice_message[language]));
  strings.set_wayland_recommendation_title(
      Text(localization::wayland_recommendation_title[language]));
  strings.set_wayland_recommendation_message(
      Text(localization::wayland_recommendation_message[language]));
  strings.set_wayland_notice_acknowledge(
      Text(localization::wayland_notice_acknowledge[language]));
  strings.set_service_setup_title(
      Text(localization::windows_service_setup_title[language]));
  strings.set_service_setup_message(
      Text(localization::windows_service_setup_message[language]));
  strings.set_service_settings_label(
      Text(localization::windows_service_settings_label[language]));
  strings.set_install_service(
      Text(localization::install_windows_service[language]));
  strings.set_service_installed(
      Text(localization::windows_service_installed[language]));
  strings.set_repair_service(
      Text(localization::repair_windows_service[language]));
  strings.set_service_repair_title(
      Text(localization::windows_service_repair_title[language]));
  strings.set_service_repair_message(
      Text(localization::windows_service_repair_message[language]));
  strings.set_do_not_remind(
      Text(localization::do_not_remind_again[language]));
  strings.set_notification(Text(localization::notification[language]));
  strings.set_service_suppressed_message(
      Text(localization::windows_service_prompt_suppressed_message[language]));
  strings.set_self_hosted_settings(
      Text(localization::self_hosted_server_settings[language]));
  strings.set_access_website(Text(localization::access_website[language]));
  strings.set_release_date_label(Text(localization::release_date[language]));
  strings.set_later(Text(localization::cancel[language]));
  return language;
}

template <typename Window>
inline int ApplyStreamWindowStrings(
    const slint::ComponentHandle<Window>& window, int language_index) {
  const int language =
      localization::detail::ClampLanguageIndex(language_index);
  auto& strings = window->template global<ui::StreamStrings>();
  strings.set_window_minimize(Text(localization::window_minimize[language]));
  strings.set_window_maximize(Text(localization::window_maximize[language]));
  strings.set_window_restore(Text(localization::window_restore[language]));
  strings.set_window_close(Text(localization::window_close[language]));
  strings.set_remote_update_title(Text(localization::remote_update_title[language]));
  strings.set_remote_update(Text(localization::remote_update[language]));
  strings.set_remote_update_dismiss(Text(localization::remote_update_dismiss[language]));
  strings.set_open_display_window(Text(localization::Literal("在独立窗口中打开", language)));
  strings.set_cannot_open_display_window(Text(localization::Literal("无法将此屏幕分离为独立窗口。", language)));
  strings.set_display_window_quality_hint(Text(localization::Literal("同时显示多路画面可能会影响画质体验。", language)));
  strings.set_privacy_unlocked_title(Text(localization::privacy_unlocked_title[language]));
  strings.set_privacy_unlocked_message(Text(localization::privacy_unlocked_message[language]));
  strings.set_privacy_unlock_confirm(Text(localization::privacy_unlock_confirm[language]));
  strings.set_privacy_unlock_lock(Text(localization::privacy_unlock_lock[language]));
  strings.set_privacy_enable(Text(localization::privacy_enable[language]));
  strings.set_privacy_disable(Text(localization::privacy_disable[language]));
  strings.set_super_screen(Text(localization::Literal("超级屏", language)));
  strings.set_super_screen_tooltip(Text(localization::Literal("超级屏：自定义远程虚拟屏幕分辨率与刷新率", language)));
  strings.set_super_screen_subtitle(Text(localization::Literal("自定义远控虚拟画面规格与物理屏状态", language)));
  strings.set_super_screen_state_off(Text(localization::Literal("未开启", language)));
  strings.set_super_screen_state_unavailable(Text(localization::Literal("不可用", language)));
  strings.set_super_screen_state_starting(Text(localization::Literal("正在开启…", language)));
  strings.set_super_screen_state_stopping(Text(localization::Literal("正在恢复…", language)));
  strings.set_super_screen_state_failed(Text(localization::Literal("开启失败", language)));
  strings.set_super_screen_state_active_solo(Text(localization::Literal("运行中 · 物理屏已关", language)));
  strings.set_super_screen_state_active_extend(Text(localization::Literal("运行中 · 扩展屏", language)));
  strings.set_super_screen_mode_label(Text(localization::Literal("物理屏幕模式", language)));
  strings.set_super_screen_mode_solo(Text(localization::Literal("仅超级屏", language)));
  strings.set_super_screen_mode_solo_desc(Text(localization::Literal("关闭所有物理屏幕", language)));
  strings.set_super_screen_mode_extend(Text(localization::Literal("扩展超级屏", language)));
  strings.set_super_screen_mode_extend_desc(Text(localization::Literal("保留物理屏并新增一块", language)));
  strings.set_super_screen_match_local(Text(localization::Literal("匹配本机", language)));
  strings.set_super_screen_custom_size(Text(localization::Literal("自定义宽高…", language)));
  strings.set_super_screen_width(Text(localization::Literal("宽度", language)));
  strings.set_super_screen_height(Text(localization::Literal("高度", language)));
  strings.set_super_screen_refresh_rate(Text(localization::Literal("刷新率", language)));
  strings.set_super_screen_sync_fps(Text(localization::Literal("同步远程采集帧率", language)));
  strings.set_super_screen_sync_fps_desc(Text(localization::Literal("开启后自动匹配与刷新率相近的流畅传输帧率", language)));
  strings.set_super_screen_enable(Text(localization::Literal("开启超级屏", language)));
  strings.set_super_screen_retry(Text(localization::Literal("重新尝试开启超级屏", language)));
  strings.set_super_screen_apply(Text(localization::Literal("应用新配置", language)));
  strings.set_super_screen_disable_short(Text(localization::Literal("关闭并恢复", language)));
  strings.set_super_screen_disable_solo(Text(localization::Literal("关闭超级屏并恢复物理屏", language)));
  strings.set_super_screen_disable_extend(Text(localization::Literal("关闭超级屏", language)));
  strings.set_super_screen_update_required(Text(localization::Literal("需更新远程客户端", language)));
  strings.set_super_screen_footer_hint(Text(localization::Literal("关闭超级屏或断开远控时，远程物理屏幕将自动恢复", language)));
  strings.set_super_screen_legacy_notice(Text(localization::Literal("远程设备的客户端版本较旧，请将其更新至最新版本后即可开启超级屏功能。", language)));
  strings.set_super_screen_60hz_notice(Text(localization::Literal("当前远程环境仅支持 60Hz 标准刷新率，仍可自由使用任意自定义分辨率与关闭物理屏幕。", language)));
  strings.set_super_screen_range_hint(Text(localization::Literal("支持范围 800×600 至 7680×4320（偶数）", language)));
  strings.set_super_screen_range_invalid(Text(localization::Literal("请输入有效偶数宽高：宽度 800–7680，高度 600–4320", language)));
  strings.set_restore_original_display(Text(localization::Literal("恢复原屏", language)));
  strings.set_view_only(Text(localization::Literal("仅观看", language)));
  strings.set_view_only_notice(Text(localization::Literal("当前处于仅观看模式", language)));
  strings.set_enable_view_only(Text(localization::Literal("开启仅观看", language)));
  strings.set_send_shortcut(Text(localization::send_shortcut[language]));
  strings.set_resume_control(Text(localization::Literal("恢复控制", language)));
  strings.set_settings(Text(localization::settings[language]));
  strings.set_game_mode(Text(localization::Literal("游戏模式", language)));
#ifdef __APPLE__
  constexpr auto exit_shortcut = "Control+Option+Return";
#else
  constexpr auto exit_shortcut = "Ctrl+Alt+Enter";
#endif
  strings.set_exit_game_mode(Text(localization::Literal("退出游戏模式", language) + " (" + exit_shortcut + ")"));
  auto exit_hint = localization::Literal("按 {0} 退出游戏模式", language);
  if (const auto pos = exit_hint.find("{0}"); pos != std::string::npos)
    exit_hint.replace(pos, 3, exit_shortcut);
  strings.set_game_mode_exit_hint(Text(exit_hint));
  strings.set_mouse_sensitivity(Text(localization::mouse_sensitivity[language]));
  strings.set_wheel_sensitivity(Text(localization::wheel_sensitivity[language]));
  strings.set_keyboard(Text(localization::Literal("键盘", language)));
  auto& mapping = window->template global<ui::MappingStrings>();
  mapping.set_title(Text(localization::Literal("按键映射", language)));
  mapping.set_source(Text(localization::Literal("本地按键", language)));
  mapping.set_target(Text(localization::Literal("远端按键", language)));
  mapping.set_scheme(Text(localization::Literal("映射方案", language)));
  mapping.set_plain(Text(localization::Literal("原始按键", language)));
  mapping.set_shortcuts(Text(localization::Literal("快捷键习惯", language)));
  mapping.set_physical(Text(localization::Literal("物理位置", language)));
  mapping.set_custom(Text(localization::Literal("自定义", language)));
  mapping.set_reset(Text(localization::Literal("恢复默认", language)));
  mapping.set_save(Text(localization::Literal("保存", language)));
  mapping.set_cancel(Text(localization::Literal("取消", language)));
  mapping.set_device(Text(localization::Literal("仅此设备", language)));
  mapping.set_notice(Text(localization::Literal("部分快捷键可能只在本机生效，远端不会响应。", language)));
  strings.set_invert_wheel(Text(localization::invert_wheel[language]));
  strings.set_global_keyboard_hook(Text(localization::Literal("转发系统快捷键（全局键盘钩子）", language)));
  strings.set_video_settings_unavailable(
      Text(localization::video_settings_unavailable[language]));
  strings.set_video_quality(Text(localization::video_quality[language]));
  strings.set_frame_rate(Text(localization::video_frame_rate[language]));
  strings.set_remote_resolution(Text(localization::resolution[language]));
  strings.set_adaptation_policy(
      Text(localization::video_adaptation_policy[language]));
  strings.set_quality_low(Text(localization::video_quality_low[language]));
  strings.set_quality_medium(
      Text(localization::video_quality_medium[language]));
  strings.set_quality_high(Text(localization::video_quality_high[language]));
  strings.set_priority_frame_rate(
      Text(localization::video_priority_frame_rate[language]));
  strings.set_priority_quality(
      Text(localization::video_priority_quality[language]));
  strings.set_priority_balanced(
      Text(localization::video_priority_balanced[language]));
  strings.set_audio(Text(localization::audio_capture[language]));
  strings.set_clipboard_enable(Text(localization::clipboard_enable[language]));
  strings.set_clipboard_disable(Text(localization::clipboard_disable[language]));
  strings.set_clipboard_global_off(Text(localization::Literal("请先在设置中开启剪贴板同步", language)));
  strings.set_mute(Text(localization::mute[language]));
  strings.set_select_file(Text(localization::select_file[language]));
  strings.set_file_browser_tooltip(Text(localization::Literal("文件传输", language) + "\n" +
      localization::Literal("打开后，对方可在本次连接中浏览本机目录并发送文件。", language)));
  strings.set_file_request_hint(Text(localization::Literal("对方希望传输文件，请点击文件夹按钮。", language)));
  strings.set_show_stats(
      Text(localization::show_net_traffic_stats[language]));
  strings.set_hide_stats(
      Text(localization::hide_net_traffic_stats[language]));
  strings.set_fullscreen(Text(localization::fullscreen[language]));
  strings.set_fullscreen_window(Text(localization::Literal("全屏显示此窗口", language)));
  strings.set_exit_fullscreen(Text(localization::exit_fullscreen[language]));
  strings.set_disconnect(Text(localization::disconnect[language]));
  strings.set_confirm_disconnect(
      Text(localization::stream_confirm_disconnect[language]));
  strings.set_automatic_lock_description(Text(localization::stream_automatic_lock[language]));
  strings.set_lock_remote(Text(localization::lock_remote[language]));
  strings.set_lock_and_disconnect(Text(localization::stream_lock_and_disconnect[language]));
  strings.set_other_controllers(Text(localization::stream_other_controllers[language]));
  strings.set_requesting_lock(Text(localization::stream_requesting_lock[language]));
  strings.set_lock_unconfirmed(Text(localization::stream_lock_unconfirmed[language]));
  strings.set_disconnect_description(
      Text(localization::stream_disconnect_description[language]));
  strings.set_cancel(Text(localization::cancel[language]));
  strings.set_file_transfer(
      Text(localization::file_transfer_progress[language]));
  strings.set_expand_control(Text(localization::expand_control_bar[language]));
  strings.set_collapse_control(
      Text(localization::collapse_control_bar[language]));
  strings.set_stats_in(Text(localization::in[language]));
  strings.set_stats_out(Text(localization::out[language]));
  strings.set_stats_loss_rate(Text(localization::loss_rate[language]));
  strings.set_fps_label(Text(localization::Literal("帧率", language)));
  strings.set_target_fps_label(Text(localization::Literal("目标帧率", language)));
  strings.set_stats_resolution(Text(localization::resolution[language]));
  strings.set_stats_video_latency(Text(localization::video_latency[language]));
  strings.set_stats_connection_latency(Text(localization::connection_latency[language]));
  strings.set_stats_connection_mode(
      Text(localization::connection_mode[language]));
  strings.set_stats_local_endpoint(Text(localization::Literal("本端地址", language)));
  strings.set_stats_remote_endpoint(Text(localization::Literal("对端地址", language)));
  strings.set_stats_controller(Text(localization::Literal("控制端", language)));
  strings.set_stats_host(Text(localization::Literal("被控端", language)));
  strings.set_stats_capture(Text(localization::Literal("采集方式", language)));
  strings.set_stats_encoder(Text(localization::remote_video_encoder[language]));
  strings.set_stats_decoder(Text(localization::local_video_decoder[language]));
  strings.set_stats_encryption(
      Text(localization::transport_encryption[language]));
  strings.set_stats_encryption_enabled(
      Text(localization::transport_encryption_enabled[language]));
  strings.set_stats_encryption_disabled(
      Text(localization::transport_encryption_disabled[language]));
  return language;
}

}  // namespace crossdesk::ui_localization


#endif
