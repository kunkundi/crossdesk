/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-01
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _REMOTE_ACTION_H_
#define _REMOTE_ACTION_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <remote_cursor_shape.h>
#include <video_frame_rates.h>
#include <display_resolution.h>

namespace crossdesk {

enum ControlType {
  invalid = -1,
  mouse = 0,
  keyboard = 1,
  audio_capture = 2,
  host_infomation = 3,
  display_id = 4,
  service_status = 5,
  service_command = 6,
  keyboard_state = 7,
  cursor_state = 8,
  privacy_command = 9,
  privacy_status = 10,
  video_settings = 11,
  video_settings_status = 12,
  text_input = 13,
  video_codec_status = 14,
  display_resolution = 15,
  display_resolution_status = 16,
  touch_frame = 17,
  microphone_request = 18,
  microphone_status = 19,
  cursor_image = 20,
  display_windows = 21,
  disconnect_lock_request = 22,
  disconnect_lock_result = 23,
  super_screen_command = 24,
  super_screen_status = 25,
};

enum class MicrophoneState { off, ready, busy, unavailable };
struct MicrophoneControl {
  uint32_t request_id;
  MicrophoneState state;
};

enum MouseFlag {
  move = 0,
  left_down,
  left_up,
  right_down,
  right_up,
  middle_down,
  middle_up,
  wheel_vertical,
  wheel_horizontal,
  // Append only. Older peers use 7 and 8 for scrolling.
  back_down = 9,
  back_up,
  forward_down,
  forward_up,
};

// Button slots are shared by ownership, native state and disconnect cleanup.
inline constexpr std::array kMouseButtonUps{left_up, right_up, middle_up, back_up, forward_up};
inline constexpr std::size_t kMouseButtonCount = kMouseButtonUps.size();
inline constexpr unsigned kAllMouseButtons = (1u << kMouseButtonCount) - 1;

constexpr bool IsSideButton(MouseFlag flag) {
  return flag >= back_down && flag <= forward_up;
}

// Ownership and release masks use contiguous bits, skipping both wheel flags.
constexpr int MouseButtonIndex(MouseFlag flag) {
  if (flag >= left_down && flag <= middle_up) return (flag - left_down) / 2;
  if (IsSideButton(flag)) return 3 + (flag - back_down) / 2;
  return -1;
}

constexpr bool IsMouseButtonUp(MouseFlag flag) {
  return MouseButtonIndex(flag) >= 0 && (flag & 1) == 0;
}

enum KeyFlag { key_down = 0, key_up };
enum ServiceCommandFlag { send_sas = 0, lock_workstation };

// Largest relative displacement accepted from one packet, in host pixels.
inline constexpr float kMaxRelativeMouseDelta = 10000.0f;

// Legacy wheel steps are signed. Allow the CLI's 10 x 120 maximum while
// bounding the number of button pairs X11 emits for a single action.
inline constexpr int kMaxWheelSteps = 1200;

constexpr bool ValidWheelSteps(int steps) {
  return steps >= -kMaxWheelSteps && steps <= kMaxWheelSteps;
}

// stationary is used only in reconstructed host frames.
enum class TouchPhase { down, move, up, cancel, stationary };
inline constexpr int kMaxTouchContacts = 10;
enum PenFlags { pen_barrel = 1, pen_eraser = 2 };
struct PenSample {
  float pressure;  // Normalized to [0, 1].
  int tilt_x, tilt_y;  // Degrees from perpendicular, in display coordinates.
  int flags;
};
struct TouchContact {
  int id;
  TouchPhase phase;
  float x, y;  // Normalized within the selected display.
  std::optional<PenSample> pen{};
};

struct Mouse {
  float x;
  float y;
  int s;
  MouseFlag flag;
  // Position-free packet: the host must not warp the pointer to (x, y).
  bool relative;
  // Displacement in host display pixels, read when relative && flag == move.
  float dx;
  float dy;
  // Signed 1/120-notch units for precise scrolling. Zero uses legacy steps (s).
  int wheel_delta;
};

struct Key {
  std::size_t key_value;
  uint32_t scan_code;
  bool extended;
  KeyFlag flag;
};

inline constexpr std::size_t kMaxKeyboardStateKeys = 32;

struct KeyboardStateKey {
  std::size_t key_value;
  uint32_t scan_code;
  bool extended;
};

struct KeyboardState {
  uint32_t seq;
  std::size_t pressed_count;
  KeyboardStateKey pressed_keys[kMaxKeyboardStateKeys];
};

// A controller can report a subset of the locks. Unknown is distinct from off.
struct KeyboardLocks {
  std::optional<bool> caps;
  std::optional<bool> num;
  std::optional<bool> scroll;

  bool Empty() const { return !caps && !num && !scroll; }
};

// Optional presentation metadata. Zero preserves pre-metadata peers' behavior.
enum class CursorRenderMode : uint8_t {
  legacy = 0,
  separate,
  embedded,
  hidden,
  unknown,
};

enum class CursorHiddenReason : uint8_t {
  unspecified = 0,
  system_hidden,
  system_suppressed,
  no_pointing_device,
  sampling_failed,
  secure_desktop_pending,
};

struct CursorState {
  uint32_t seq;
  bool visible;
  RemoteCursorShape shape;
  bool position_valid;
  float x;
  float y;
  // Normalized displacement from the input hotspot to the visible cursor
  // anchor. This is presentation metadata and must not affect input mapping.
  float visual_offset_x;
  float visual_offset_y;
  int display_id;
  // Whether receivers should apply the position fields in this message.
  // Shape-only updates set this to false so cursor appearance can remain
  // responsive while position feedback to the input source is suppressed.
  bool position_update;
  // Keep visible/shape for old receivers; new receivers can distinguish an
  // embedded pointer from a hidden pointer and an unavailable sample.
  CursorRenderMode render_mode;
  CursorHiddenReason hidden_reason;
  uint64_t image_id;  // Zero selects the semantic cursor.
};

inline constexpr uint32_t kMaxCursorImageEdge = 256;
inline constexpr std::size_t kMaxCursorImageBase64 = 64 * 1024;

struct CursorImage {
  uint64_t image_id = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  int32_t hotspot_x = 0;
  int32_t hotspot_y = 0;
  float scale_factor = 1.0f;
  std::string data;  // Base64-encoded PNG.
  std::string and_xor_mask{};  // Optional Base64-encoded monochrome cursor planes.
};

enum class HostPlatform { Unknown, Windows, MacOS, Linux, IOS, Android, HarmonyOS };

const char* HostPlatformName(HostPlatform platform);
HostPlatform ParseHostPlatform(const std::string& platform);

struct HostInfo {
  char host_name[64];
  std::size_t host_name_size;
  // Optional; an empty string means the peer version is unknown.
  char app_version[64];
  // Optional on the wire; missing or unrecognized values are unknown.
  HostPlatform platform;
  char** display_list;
  std::size_t display_num;
  int* left;
  int* top;
  int* right;
  int* bottom;
  // Optional capability; absent in legacy desktop and web host information.
  bool supports_privacy_screen;
  bool supports_video_settings;
  bool supports_microphone;
  bool supports_high_frame_rate;
  bool supports_video_codec_status;
  bool supports_text_input;
  bool supports_relative_mouse;
  bool supports_precise_wheel;
  bool supports_side_buttons;
  bool supports_display_windows;
  bool supports_display_input;
  bool supports_separate_display_cursor;
  bool display_windows_reported;  // The host explicitly advertised support or lack of it.
  bool supports_native_touch;
  bool supports_native_pen;
  bool uses_wayland_pointer;  // True only when the active mouse controller uses the Wayland portal.
  bool supports_deskhub_preview;
  bool supports_deskhub_resolution;
  bool supports_deskhub_fps15;
  bool supports_deskhub_bandwidth;
  // Optional; legacy peers keep the original single-file transfer UI.
  bool supports_file_browser;
  bool supports_file_drag_out;
  bool supports_chunked_clipboard_text;
  bool supports_clipboard_write_ack;
  bool supports_file_clipboard;
  bool supports_clipboard_folders;
  bool supports_clipboard_images;
  int file_clipboard_version;
  // A controller advertises this after its cursor receiver is ready.
  bool supports_cursor_image;
  bool wayland_share_ended;  // The host needs a new portal session to resume capture.
  bool supports_super_screen;
  bool supports_super_screen_high_refresh;
};

struct ServiceStatus {
  bool available;
  char interactive_stage[32];
  bool elevated_input_blocked;
};

struct ServiceCommand {
  ServiceCommandFlag flag;
};

enum class PrivacyState { unsupported, off, starting, on, stopping, failed };
enum class PrivacyCommandFlag { query, enable, disable, lock };
struct PrivacyCommand {
  PrivacyCommandFlag flag;
  bool block_local_input;
};
struct PrivacyStatus {
  PrivacyState state;
  bool supported;
  bool input_block_supported;
  bool overlay_active;
  bool input_blocked;
  bool remote_paused;
  uint32_t revision;
  char reason[256];
  // Monotonic event counter retained across status heartbeats and recovery.
  uint32_t local_unlock_revision;
  bool physical_displays_off;
  bool lock_screen_supported;
};

enum class SuperScreenState {
  unsupported = 0,
  off,
  starting,
  active,
  stopping,
  failed,
};

enum class SuperScreenCommandFlag {
  query = 0,
  enable,
  update,
  disable,
};

struct SuperScreenCommand {
  SuperScreenCommandFlag flag = SuperScreenCommandFlag::query;
  uint32_t request_id = 0;
  int width = 0;
  int height = 0;
  int refresh_rate = 60;
  bool turn_off_physical_displays = true;
  bool sync_capture_fps = true;
  int replace_display_index = -1;
  std::string replace_display_name;
};

struct SuperScreenStatus {
  SuperScreenState state = SuperScreenState::unsupported;
  bool supported = false;
  bool high_refresh_supported = false;
  bool fallback_60hz = false;
  bool physical_displays_off = false;
  int width = 0;
  int height = 0;
  int refresh_rate = 60;
  int display_index = -1;
  uint32_t revision = 0;
  uint32_t request_id = 0;
  std::string error_code;
  int replaced_display_index = -1;
  std::string virtual_display_name;
};

inline bool ValidSuperScreenResolution(int width, int height) {
  return width >= 800 && width <= 7680 && height >= 600 && height <= 4320 &&
         (width % 2) == 0 && (height % 2) == 0;
}

inline bool ValidSuperScreenRefreshRate(int refresh_rate) {
  return refresh_rate >= 24 && refresh_rate <= 240;
}

inline int MapSuperScreenRefreshToCaptureFps(int refresh_rate,
                                             bool high_frame_rate_supported) {
  if (!high_frame_rate_supported) return 60;
  if (refresh_rate >= 144) return 144;
  if (refresh_rate >= 90) return 120;
  return 60;
}

struct VideoSettings {
  int quality;     // 0: low, 1: medium, 2: high
  int frame_rate;  // One of kVideoFrameRates.
  int preference;  // 0: frame rate, 1: quality, 2: balanced
  uint32_t request_id;
  bool accepted;  // Only meaningful in video_settings_status.
};

struct VideoCodecStatus {
  char encoder[128];
  char hevc_timeout_stream[128];
  char capture_method[64];
};

inline bool ValidVideoSettings(const VideoSettings& settings) {
  return settings.quality >= 0 && settings.quality <= 2 &&
         IsVideoFrameRate(settings.frame_rate) &&
         settings.preference >= 0 && settings.preference <= 2;
}

inline constexpr std::size_t kMaxTextInputBytes = 16 * 1024;

struct RemoteAction {
  ControlType type = ControlType::invalid;
  union {
    Mouse m;
    Key k;
    KeyboardState ks;
    CursorState cs;
    HostInfo i;
    bool a;
    MicrophoneControl microphone;
    int d;
    ServiceStatus ss;
    ServiceCommand c;
    PrivacyCommand pc;
    PrivacyStatus ps;
    VideoSettings vs;
    VideoCodecStatus vcs;
  };

  // A host accepting committed text can separately request IME keystrokes.
  // Absence means the host only knows the legacy supports_text_input flag.
  std::optional<bool> prefers_ime_keys;

  // Only an initial keyboard_state snapshot requests a lock state change.
  // Absent on ordinary heartbeats, releases and legacy peers.
  KeyboardLocks keyboard_locks;

  // Only hosts supporting a one-time lock advertise their disconnect policy.
  std::optional<bool> lock_on_disconnect;
  bool other_controllers_connected = false;
  uint32_t lock_request_id = 0;
  bool lock_accepted = false;

  // Optional order of pointer events across the motion and reliable streams.
  uint64_t pointer_sequence = 0;
  int mouse_display = -1;  // An absolute pointer target, or the host-selected display.
  // An absolute left release can request a minimum press for polling apps.
  bool mouse_click_compatibility = false;

  // Committed UTF-8 text. Kept outside the POD union for automatic ownership.
  std::string text;
  CursorImage cursor_bitmap;
  std::vector<int> window_displays;
  bool separate_display_cursor = false;
  // Changed contacts in one sampling frame. An empty frame cancels the gesture.
  std::vector<TouchContact> contacts;
  int touch_display = 0;
  // Optional host information extension, also returned with resolution status.
  std::vector<DisplayResolutionInfo> display_resolutions;
  DisplayResolutionChange resolution_change;
  // Controller preferences sent with its initial host information.
  std::vector<DisplayResolutionPreference> preferred_display_resolutions;
  SuperScreenCommand super_screen_command;
  SuperScreenStatus super_screen_status;

  std::string to_json() const;
  bool from_json(const std::string& json_string);

  static std::string ToJson(const RemoteAction& action);
  static bool FromJson(const std::string& json_string, RemoteAction& output);
};

// Releases the dynamically allocated display arrays held by host information.
// Other RemoteAction variants require no explicit cleanup and are left unchanged.
void FreeRemoteAction(RemoteAction& action);

// One display as advertised in host information; bounds are virtual-desktop
// pixel coordinates.
struct HostDisplay {
  std::string name;
  int left = 0;
  int top = 0;
  int right = 0;
  int bottom = 0;
};

// Builds the host_infomation message advertised on every new connection.
// |host_name| is UTF-8 and truncated at a character boundary to fit the wire
// field size. The display arrays are heap-allocated with the same layout the
// decoder produces; release the result with FreeRemoteAction. An allocation
// failure yields an empty display list rather than a partially filled one.
// Missing or oversized app versions are advertised as unknown (empty).
RemoteAction MakeHostInformation(const std::string& host_name,
                                 const std::vector<HostDisplay>& displays,
                                 bool supports_privacy_screen,
                                 const std::string& app_version = {},
                                 HostPlatform platform = HostPlatform::Unknown);

// True only on hosts whose mouse controller injects position-free packets.
bool HostSupportsRelativeMouse();

}  // namespace crossdesk

#endif
