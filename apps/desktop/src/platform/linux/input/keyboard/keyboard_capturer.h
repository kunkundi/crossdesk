/*
 * @Author: DI JUNKUN
 * @Date: 2024-11-22
 * Copyright (c) 2024 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _KEYBOARD_CAPTURER_H_
#define _KEYBOARD_CAPTURER_H_

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "captured_key_press.h"
#include "device_controller.h"

struct DBusConnection;
struct DBusMessageIter;
struct _XDisplay;
struct xkb_compose_state;

namespace crossdesk {

class WaylandPortalClosedWatch;

class PlatformKeyboardCapturer final : public KeyboardCapturer {
 public:
  PlatformKeyboardCapturer();
  virtual ~PlatformKeyboardCapturer();

 public:
  virtual int Hook(OnKeyAction on_key_action, void* user_ptr);
  virtual int Unhook();
  void SetExpectedFocus(unsigned long window) { expected_focus_ = window; }
  bool IsHookActive() const override { return running_.load(); }
  bool SupportsTextInput() const override;
  int SendTextCommand(const std::string& text) override;
  int SendTextCommand(const std::string& text, const TextInputContext& context) override;
  bool NeedsKeyRepeatRelease();
  void SetWaylandCancellation(const std::atomic<bool>* reset) { wayland_reset_ = reset; }
  void PreauthorizeWaylandInput();
  void EndWaylandInput();
  virtual int SendKeyboardCommand(int key_code, bool is_down,
                                  uint32_t scan_code = 0,
                                  bool extended = false);

 private:
  struct RawKeyPress {
    unsigned long time = 0;
    int source_id = 0;
  };
  bool RefreshXTestDevices();
  void CaptureKey(int source_id, int x11_keycode, bool is_down, uint32_t time);
  void ObserveKeyRelease(int source_id, int x11_keycode, uint32_t time);
  void ReleaseDeviceKeys(int source_id);
  void ForwardRelease(const KeyboardKey& key);
  void RunCapture();
  bool CaptureLayoutText(int x11_keycode, KeyboardLayoutMode mode,
                         int* typing_key = nullptr);
  void ResetCompose();

  bool InitWaylandPortal();
  bool UseWaylandPortal();
  bool HasWaylandTextBackend(bool allow_virtual_keyboard) const;
  bool HasVirtualKeyboardProtocol() const;
  struct WaylandTextKeyboard;
  std::shared_ptr<WaylandTextKeyboard> text_keyboard_;
  int SendVirtualKeyboardText(const std::vector<unsigned long>& symbols);
  int SendX11Text(const std::vector<unsigned long>& symbols);
  void ReleaseTextKeycodes();
  void CleanupWaylandPortal();
  int SendWaylandKeyboardCommand(int key_code, bool is_down, uint32_t scan_code,
                                 bool extended);
  bool NotifyWaylandKeyboardKeysym(int keysym, uint32_t state);
  bool NotifyWaylandKeyboardKeycode(int keycode, uint32_t state);
  bool SendWaylandPortalVoidCall(const char* method_name,
                                 const std::function<void(DBusMessageIter*)>&
                                     append_args);

 private:
  _XDisplay* display_;
  // Capture owns a separate connection, including its XKB event queue.
  _XDisplay* capture_display_ = nullptr;
  unsigned long expected_focus_ = 0;
  unsigned long capture_focus_ = 0;
  bool capture_has_focus_ = false;
  unsigned int capture_xkb_state_ = 0;
  xkb_compose_state* compose_ = nullptr;
  int xi_opcode_ = 0;
  int xkb_event_base_ = 0;
  OnKeyAction on_key_action_ = nullptr;
  void* user_ptr_ = nullptr;
  std::unordered_set<int> xtest_devices_;
  std::unordered_map<uint64_t, CapturedKeyPress<uint32_t>> captured_keys_;
  std::array<RawKeyPress, 256> raw_presses_{};
  std::atomic<bool> running_;
  std::thread event_thread_;
  std::mutex x11_injection_mutex_;
  // Only codes that were unassigned before text injection are stored here.
  struct AssignedTextSymbol {
    unsigned long symbol;
    std::chrono::steady_clock::time_point last_use;
  };
  std::unordered_map<unsigned int, AssignedTextSymbol> assigned_text_symbols_;
  unsigned int AssignTextKeycode(unsigned long symbol);
  bool x11_xtest_available_ = false;
  const std::atomic<bool>* wayland_reset_ = nullptr;
  bool use_wayland_portal_ = false;
  std::string legacy_screen_session_;
  std::shared_ptr<WaylandPortalClosedWatch> legacy_keyboard_watch_;
  mutable std::once_flag text_backend_probe_;
  mutable bool wayland_text_available_ = false;
  bool wayland_portal_unavailable_ = false;
  bool wayland_init_attempted_ = false;
  DBusConnection* dbus_connection_ = nullptr;
  std::string wayland_session_handle_;
};
}  // namespace crossdesk
#endif
