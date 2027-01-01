#include <jni.h>
#include <filesystem>
#include <android/native_window_jni.h>
#include <android/data_space.h>
#include <dlfcn.h>
#include <libyuv.h>
#include <minirtc.h>
#include <remote_action.h>
#include <app_version.h>
#include <stream_names.h>
#include <system_audio_stream.h>
#include <web_clipboard_protocol.h>
#include <display_receiver.h>
#include <nlohmann/json.hpp>
#include <array>
#include <atomic>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <stdexcept>
#include <vector>
#include "controller_protocol.h"
#include "microphone_input.h"
#include <mobile_game_input.h>
#include <mobile_game_layout.h>
#include <mobile_keyboard_mapping.h>
#include <mobile_id_proxy.h>
#include <mobile_cursor_presentation.h>
#include <mobile_focus_tap.h>
#include "mobile_direct_connection.h"
#include "../../../libs/controller/include/mobile_device_trust.h"
#include "../../../libs/controller/include/mobile_wake.h"
#include "mobile_windows_unlock.h"
#include "file_transfer_session.h"
#include <mobile_file_browser.h>
#include "latest_frame_worker.h"
#include "video_picture.h"
#include "video_timing.h"

namespace {
using namespace crossdesk;
using nlohmann::json;
JavaVM* vm = nullptr;
struct Environment {
  JNIEnv* env = nullptr;
  bool attached = false;
  Environment() {
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
      attached = vm->AttachCurrentThread(&env, nullptr) == JNI_OK;
    }
  }
  ~Environment() { if (attached) vm->DetachCurrentThread(); }
};
std::string String(JNIEnv* env, jstring value) {
  if (!value) return {};
  const char* bytes = env->GetStringUTFChars(value, nullptr);
  std::string result = bytes ? bytes : "";
  if (bytes) env->ReleaseStringUTFChars(value, bytes);
  return result;
}
// Decode standard UTF-8 to UTF-16 so supplementary characters and
// embedded NUL bytes do not trigger ART Modified UTF-8 aborts.
jstring NewJavaStringFromUtf8(JNIEnv* env, const char* data, size_t len) {
  if (!env) return nullptr;
  if (!data || len == 0) {
    const jchar empty = 0;
    return env->NewString(&empty, 0);
  }
  const auto* bytes = reinterpret_cast<const uint8_t*>(data);
  std::vector<jchar> utf16;
  utf16.reserve(len);
  size_t i = 0;
  while (i < len) {
    const uint8_t lead = bytes[i];
    if (lead < 0x80) {
      utf16.push_back(static_cast<jchar>(lead));
      ++i;
      continue;
    }
    if (lead >= 0xC2 && lead <= 0xDF) {
      if (i + 1 < len && (bytes[i + 1] & 0xC0) == 0x80) {
        const uint32_t cp =
            (static_cast<uint32_t>(lead & 0x1F) << 6) |
            static_cast<uint32_t>(bytes[i + 1] & 0x3F);
        utf16.push_back(static_cast<jchar>(cp));
        i += 2;
        continue;
      }
    } else if (lead >= 0xE0 && lead <= 0xEF) {
      if (i + 2 < len && (bytes[i + 1] & 0xC0) == 0x80 &&
          (bytes[i + 2] & 0xC0) == 0x80) {
        const uint32_t cp =
            (static_cast<uint32_t>(lead & 0x0F) << 12) |
            (static_cast<uint32_t>(bytes[i + 1] & 0x3F) << 6) |
            static_cast<uint32_t>(bytes[i + 2] & 0x3F);
        if (cp >= 0x800 && (cp < 0xD800 || cp > 0xDFFF)) {
          utf16.push_back(static_cast<jchar>(cp));
          i += 3;
          continue;
        }
      }
    } else if (lead >= 0xF0 && lead <= 0xF4) {
      if (i + 3 < len && (bytes[i + 1] & 0xC0) == 0x80 &&
          (bytes[i + 2] & 0xC0) == 0x80 &&
          (bytes[i + 3] & 0xC0) == 0x80) {
        const uint32_t cp =
            (static_cast<uint32_t>(lead & 0x07) << 18) |
            (static_cast<uint32_t>(bytes[i + 1] & 0x3F) << 12) |
            (static_cast<uint32_t>(bytes[i + 2] & 0x3F) << 6) |
            static_cast<uint32_t>(bytes[i + 3] & 0x3F);
        if (cp >= 0x10000 && cp <= 0x10FFFF) {
          const uint32_t adjusted = cp - 0x10000;
          utf16.push_back(static_cast<jchar>(0xD800 + (adjusted >> 10)));
          utf16.push_back(static_cast<jchar>(0xDC00 + (adjusted & 0x3FF)));
          i += 4;
          continue;
        }
      }
    }
    utf16.push_back(0xFFFD);
    ++i;
  }
  return env->NewString(utf16.data(), static_cast<jsize>(utf16.size()));
}
jstring NewJavaStringFromUtf8(JNIEnv* env, const char* value) {
  if (!value) return NewJavaStringFromUtf8(env, "", 0);
  return NewJavaStringFromUtf8(env, value, std::strlen(value));
}
jstring NewJavaStringFromUtf8(JNIEnv* env, const std::string& value) {
  return NewJavaStringFromUtf8(env, value.data(), value.size());
}
struct Session;
using android_controller::VideoPicture;
void RenderVideo(Session* s, VideoPicture picture);
struct CallbackContext { Session* owner; bool controller; };
struct Session {
  mobile_controller::MobileFocusTap focus_tap;
  jobject owner = nullptr;
  jmethodID event_method, audio_method, frame_method, cursor_method;
  mobile_controller::MobileMicrophone<android_controller::MicrophoneInput> microphone;
  mobile_controller::DirectConnection direct;
  mobile_controller::WindowsUnlock windows_unlock;
  MiniRtcPeerPtr* identity = nullptr;
  MiniRtcPeerPtr* controller = nullptr;
  CallbackContext identity_context{this, false}, controller_context{this, true};
  bool proxy_remote_session = false;
  std::string host, proxy, log_path, cache_directory, identity_login, controller_login, remote;
  mobile_controller::MobileWake wake;
  std::unique_ptr<mobile_controller::DeviceTrustIdentity> trust;
  int port;
  std::atomic<bool> stopping{false};
  std::atomic<uint64_t> signal_generation{0};
  std::atomic<int> signal_status{-1};
  RemoteDisplayCatalog displays;
  std::atomic<int> display{0};
  std::atomic<bool> surface_ready{false};
  std::atomic<uint64_t> video_generation{0};
  std::mutex render_mutex, cursor_mutex;
  mobile_controller::MobileCursorPresentation cursor;
  RemoteCursorShape published_shape = RemoteCursorShape::default_cursor;
  std::shared_ptr<const CapturedCursorImage> published_bitmap;

  // Keep event submission ordered across RTC callbacks and local input.
  void PublishCursor(bool position_update = false) {
    const auto shape = cursor.Shape();
    const auto bitmap = cursor.Bitmap(shape);
    const bool appearance_changed = shape != published_shape || bitmap != published_bitmap;
    // A heartbeat can confirm a position ignored during a local drag. A late
    // bitmap or shape-only packet must never replay that position as input.
    if (!appearance_changed && !position_update) return;
    const auto& state = cursor.State();
    const auto position = HostCursorPositionFor(state, bool(bitmap));
    Environment scope;
    auto* env = scope.env;
    if (!env || stopping) return;
    jintArray colors = nullptr;
    if (appearance_changed && bitmap) {
      std::vector<jint> argb(size_t(bitmap->width) * bitmap->height);
      for (size_t i = 0; i < argb.size(); ++i) {
        const auto* p = &bitmap->rgba[i * 4];
        argb[i] = static_cast<jint>((uint32_t(p[3]) << 24) | (uint32_t(p[0]) << 16) |
                                   (uint32_t(p[1]) << 8) | p[2]);
      }
      colors = env->NewIntArray(static_cast<jsize>(argb.size()));
      if (colors) env->SetIntArrayRegion(colors, 0, argb.size(), argb.data());
    }
    if (!env->ExceptionCheck())
      env->CallVoidMethod(owner, cursor_method, static_cast<jint>(shape), colors,
          bitmap ? static_cast<jint>(bitmap->width) : 0, bitmap ? static_cast<jint>(bitmap->height) : 0,
          bitmap ? bitmap->hotspot_x : 0, bitmap ? bitmap->hotspot_y : 0,
          appearance_changed && bitmap ? cursor.DisplayScale(*bitmap) : 1.f,
          static_cast<jboolean>(appearance_changed), static_cast<jboolean>(position_update),
          position.display_id, state.x, state.y, position.x, position.y);
    if (colors) env->DeleteLocalRef(colors);
    if (env->ExceptionCheck()) { env->ExceptionClear(); return; }
    published_shape = shape;
    published_bitmap = bitmap;
  }
  void NotePointerInput() {
    std::lock_guard lock(cursor_mutex);
    cursor.NoteInput();
    PublishCursor();
  }
  ANativeWindow* window = nullptr;
  uint32_t width = 0, height = 0;
  uint64_t frame_id = 0;
  int software_format = 0;
  std::optional<VideoPicture> surface_picture;
  void DetachDecoderSurface() {
    if (surface_picture) surface_picture->RenderSurface(nullptr);
    surface_picture.reset();
  }
  mobile_controller::GameInput game;
  // A touch control and the captured mouse can hold the same button. Only
  // the first press and the last release should reach the host.
  static int MouseButtonIndex(int flag) {
    return flag >= MouseFlag::left_down && flag <= MouseFlag::middle_up ? (flag - 1) / 2 : -1;
  }
  bool GameHoldsMouseButton(int flag) const {
    const int button = MouseButtonIndex(flag);
    return button >= 0 && game.Holds(-1 - button);
  }
  void GameEvent(int control, float x, float y, int binding) {
    game.Update(static_cast<mobile_controller::GameControl>(control), x, y, binding, game_pointer,
                [this](const RemoteAction& action) {
      if (action.type == mouse) {
        const int button = MouseButtonIndex(action.m.flag);
        if (button >= 0 && buttons[button] == ButtonState::relative_down) return;
      }
      Send(action.type == mouse ? kMouseStream : kKeyboardStream, action);
    });
  }
  std::set<int> pressed_keys;
  mobile_controller::MobileKeyboardMapping physical_keyboard;
  enum class ButtonState { up, absolute_down, relative_down };
  std::array<ButtonState, 3> buttons{};
  void TrackMouseButton(int flag, ButtonState down_state) {
    const int button = MouseButtonIndex(flag);
    if (button >= 0) buttons[button] = (flag & 1) ? down_state : ButtonState::up;
  }
  mobile_controller::GamePointer game_pointer;
  android_controller::LatestFrameWorker<VideoPicture> renderer{
      [this](VideoPicture picture) { RenderVideo(this, std::move(picture)); }};
  android_controller::FileTransferSession files{
      [this](const char* stream, const char* data, size_t size) {
        return controller && !stopping
            ? MiniRtcSendReliableDataFrame(controller, data, size, stream) : -1;
      },
      [this](uint32_t id, const std::string& name, double progress, bool sending,
             const std::string& path) {
        Event(10, {{"id", id}, {"name", name}, {"progress", progress},
                   {"sending", sending}, {"path", path}});
      }};

  mobile_controller::MobileFileBrowser browser{
      files,
      [this](const std::string& message) {
        return controller && !stopping &&
            MiniRtcSendReliableDataFrame(controller, message.data(), message.size(), kControlStream) == 0;
      },
      [this](const std::string& event) { Event(15, event.data(), event.size()); }};

  void Event(int type, const char* data, size_t size) {
    if (stopping || size > 1024 * 1024) return;
    Environment scope;
    if (!scope.env) return;
    jbyteArray bytes = scope.env->NewByteArray(static_cast<jsize>(size));
    if (!bytes) return;
    scope.env->SetByteArrayRegion(bytes, 0, size, reinterpret_cast<const jbyte*>(data));
    scope.env->CallVoidMethod(owner, event_method, type, bytes);
    scope.env->DeleteLocalRef(bytes);
    if (scope.env->ExceptionCheck()) scope.env->ExceptionClear();
  }
  void Event(int type, const json& value) {
    const std::string data = value.dump(-1, ' ', false, json::error_handler_t::replace); Event(type, data.data(), data.size());
  }
  void Send(const char* stream, const std::string& data) {
    if (!controller || stopping || data.empty()) return;
    MiniRtcSendReliableDataFrame(controller, data.data(), data.size(), stream);
  }
  void Send(const char* stream, RemoteAction action) {
    if (!stopping) SendDisplayAction(controller, displays, std::move(action), stream);
  }
  void Surface(JNIEnv* env, jobject surface) {
    std::lock_guard<std::mutex> lock(render_mutex);
    ++video_generation;
    renderer.Clear();
    DetachDecoderSurface();
    if (window) ANativeWindow_release(window);
    window = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    surface_ready = window != nullptr;
    width = height = 0;
  }
  ~Session() {
    microphone.Stop();
    // API calls and destruction share the Java RTC executor. Release any
    // delivered input even when queued Java key-up events were cancelled.
    if (controller) {
      GameEvent(static_cast<int>(mobile_controller::GameControl::reset), 0, 0, 0);
      for (int key : pressed_keys) {
        RemoteAction action{}; action.type = keyboard;
        action.k = {static_cast<size_t>(key), 0, false, key_up};
        Send(kKeyboardStream, action);
      }
      for (size_t button = 0; button < buttons.size(); ++button) {
        if (buttons[button] == ButtonState::up) continue;
        const auto flag = static_cast<MouseFlag>(MouseFlag::left_up + button * 2);
        if (buttons[button] == ButtonState::relative_down) {
          Send(kMouseStream, android_controller::RelativeMouseAction(flag, 0, 0, 0));
        } else {
          RemoteAction action{};
          action.type = mouse;
          action.m = {game_pointer.x, game_pointer.y, 0, flag};
          Send(kMouseStream, action);
        }
      }
    }
    stopping = true;
    renderer.Stop();
    if (controller) {
      if (remote.find(':') != std::string::npos) direct.Stop();
      else MiniRtcLeaveConnection(controller, remote.c_str());
      MiniRtcDestroyPeer(&controller);
    }
    if (identity) MiniRtcDestroyPeer(&identity);
    Environment scope;
    Surface(scope.env, nullptr);
    if (scope.env) scope.env->DeleteGlobalRef(owner);
  }
};

void Signal(MiniRtcSignalStatus status, const char*, size_t, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (!ctx->controller && status == MiniRtcSignalConnected &&
      !ctx->owner->stopping && ctx->owner->identity) {
    // Report after every identity login, including reconnects. The server
    // ignores client_info sent through the temporary C- controller peer.
    constexpr char info[] =
        R"({"type":"client_info","version":"android-native","platform":"android"})";
    MiniRtcSendSignalMessage(ctx->owner->identity, info, sizeof(info) - 1);
  }
  if (!ctx->controller && ctx->owner->signal_status.exchange(status) != status)
    ++ctx->owner->signal_generation;
  const auto generation = ctx->owner->signal_generation.load();
  ctx->owner->Event(1, {{"controller", ctx->controller}, {"status", status}, {"generation", generation}});
}
void SignalMessage(const char* data, size_t size, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (!data || !size || size > 1024 * 1024) return;
  const auto generation = ctx->owner->signal_generation.load();
  auto message = json::parse(data, data + size, nullptr, false);
  if (!message.is_object() || !message.contains("type") || !message["type"].is_string()) return;
  const auto type = message["type"].get<std::string>();
  if (ctx->controller) {
    if (type == "join_delivery" || message.value("error_code", "") == "REMOTE_UNRESPONSIVE")
      ctx->owner->Event(11, message);
    return;
  }
  if (type == "wake_device_result") ctx->owner->wake.Receive(std::string_view(data, size));
  else if (type == "announcements" || type == "announcements_changed") ctx->owner->Event(8, data, size);
  else if (type == "presence" || type == "presence_update") {
    message["generation"] = generation;
    ctx->owner->Event(9, message);
  }
}
void Connection(MiniRtcConnectionStatus status, const char*, size_t, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (ctx->controller && !ctx->owner->direct.Status(status)) ctx->owner->Event(2, {{"status", status}});
}
void Network(const char* id, size_t size, MiniRtcTraversalMode mode,
             const MiniRtcNetTrafficStats* stats, const char*, size_t, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (!ctx->controller && mode == MiniRtcTraversalUnknown && id && size) {
    ctx->owner->Event(3, id, size);
  } else if (ctx->controller && stats) {
    ctx->owner->Event(7, android_controller::NetworkReport(*stats, mode));
  }
}
void Data(const char* data, size_t size, const char* sender, size_t sender_size,
          const char* stream, size_t stream_size, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (!ctx->controller || !data || !stream || size > kMaxClipboardBytes) return;
  const std::string name(stream, stream_size);
  if (name == kFileStream) { ctx->owner->files.Receive(data, size); return; }
  if (name == kFileFeedbackStream) { ctx->owner->files.Ack(data, size); return; }
  if (name == kMouseStream || name == kCursorImageStream) {
    if (size > kMaxCursorImageBase64 + 1024) return;
    RemoteAction action{};
    if (action.from_json(std::string(data, size))) {
      if (action.type == ControlType::cursor_image) {
        std::lock_guard lock(ctx->owner->cursor_mutex);
        ctx->owner->cursor.Store(action.cursor_bitmap);
        ctx->owner->PublishCursor();
      } else if (name == kMouseStream && action.type == ControlType::cursor_state) {
        std::lock_guard lock(ctx->owner->cursor_mutex);
        if (ctx->owner->cursor.Observe(action.cs))
          ctx->owner->PublishCursor(action.cs.position_update);
      }
      FreeRemoteAction(action);
    }
    return;
  }
  if (name == kControlStream) {
    auto* s = ctx->owner;
    // Serialize browser replies with UI requests and timers on NativeSession.RTC.
    if (mobile_controller::MobileFileBrowser::MayHandle(std::string_view(data, size))) {
      s->Event(14, data, size);
      return;
    }
    const auto response = s->windows_unlock.Handle(std::string_view(data, size), *s->trust,
        s->controller_login.substr(2), "CrossDesk Android", s->direct);
    if (!response.reply.empty()) s->Send(kControlStream, response.reply);
    if (!response.event.empty())
      s->Event(13, {{"state", response.event}, {"target", response.target}, {"blank", response.allow_blank}});
    if (response.consumed) return;
    RemoteAction action{};
    if (action.from_json(std::string(data, size))) {
      if (action.type == ControlType::host_infomation) {
        if (!s->displays.Update(action)) { FreeRemoteAction(action); return; }
        std::lock_guard lock(ctx->owner->cursor_mutex);
        ctx->owner->cursor.platform = action.i.platform;
        ctx->owner->PublishCursor();
      }
      if (action.type == microphone_status) {
        if (sender) ctx->owner->microphone.Reply(std::string_view(sender, sender_size), action.microphone);
        return;
      }
      if (action.type == ControlType::host_infomation) {
        auto message = json::parse(action.to_json());
        const auto offer = mobile_controller::MobileWake::Offer(std::string_view(data, size));
        if (!offer.empty()) message["host_info"]["wake_on_lan"] = json::parse(offer);
        s->Event(4, message);
      } else {
        const auto message = action.to_json();
        s->Event(4, message.data(), message.size());
      }
      FreeRemoteAction(action);
    }
  }
  if (name == kClipboardStream && web_clipboard::ValidText({data, size}, kMaxClipboardBytes))
    ctx->owner->Event(6, data, size);
}
void Audio(const char* data, size_t size, const char*, size_t,
           const char* stream, size_t stream_size, void* user) {
  if (!system_audio::IsSystemStream(stream, stream_size)) return;
  auto* ctx = static_cast<CallbackContext*>(user);
  auto* s = ctx->owner;
  if (!ctx->controller || s->stopping || !data || !system_audio::ValidPcmSize(size)) return;
  Environment scope;
  if (!scope.env) return;
  auto bytes = scope.env->NewByteArray(size);
  if (!bytes) return;
  scope.env->SetByteArrayRegion(bytes, 0, size, reinterpret_cast<const jbyte*>(data));
  scope.env->CallVoidMethod(s->owner, s->audio_method, bytes);
  scope.env->DeleteLocalRef(bytes);
  if (scope.env->ExceptionCheck()) scope.env->ExceptionClear();
}
void Video(const MiniRtcVideoFrame* frame, const char*, size_t,
           const char* stream, size_t stream_size, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  auto* s = ctx->owner;
  const auto generation = s->video_generation.load();
  if (!ctx->controller || s->stopping || !s->surface_ready || !frame || !stream ||
      std::string_view(stream, stream_size) != s->displays.Stream(s->display.load()) ||
      !s->displays.AcceptFrame(std::string_view(stream, stream_size))) return;
  auto picture = VideoPicture::RetainOrCopy(*frame, generation);
  if (picture) s->renderer.Submit(std::move(*picture));
}
// android.graphics.ImageFormat.YV12 uses Y, V, U planes with aligned chroma rows.
constexpr int kYv12 = 0x32315659;
using SetWindowDataSpace = int32_t (*)(ANativeWindow*, int32_t);

bool ConfigureSoftwareWindow(ANativeWindow* window, const VideoPicture& picture, int format) {
  // Android 8 lacks the dataspace setter. Use the RGB path on those devices.
  static const auto set_space = reinterpret_cast<SetWindowDataSpace>(
      dlsym(RTLD_DEFAULT, "ANativeWindow_setBuffersDataSpace"));
  if (format == kYv12 && !set_space) return false;
  if (ANativeWindow_setBuffersGeometry(window, picture.width, picture.height, format) != 0) return false;
  if (format == kYv12) return set_space(window, ADATASPACE_BT601_625) == 0;
  if (set_space) set_space(window, ADATASPACE_UNKNOWN);
  return true;
}

bool PostSoftwarePicture(ANativeWindow* window, const VideoPicture& picture, int format) {
  ANativeWindow_Buffer buffer{};
  if (ANativeWindow_lock(window, &buffer, nullptr) != 0) return false;
  const int w = picture.width, h = picture.height;
  auto* bits = static_cast<uint8_t*>(buffer.bits);
  int result = -1;
  if (bits && buffer.format == format && buffer.width == w && buffer.height == h && buffer.stride >= w) {
    if (format == kYv12 && buffer.stride % 16 == 0) {
      const int chroma_stride = (buffer.stride / 2 + 15) & ~15;
      auto* v = bits + size_t(buffer.stride) * h;
      auto* u = v + size_t(chroma_stride) * (h / 2);
      result = libyuv::NV12ToI420(picture.Y(), picture.YStride(), picture.UV(), picture.UVStride(),
                                  bits, buffer.stride, u, chroma_stride, v, chroma_stride, w, h);
    } else if (format == WINDOW_FORMAT_RGBA_8888 && buffer.stride <= INT_MAX / 4) {
      result = libyuv::NV12ToABGR(picture.Y(), picture.YStride(), picture.UV(), picture.UVStride(),
                                  bits, buffer.stride * 4, w, h);
    }
  }
  return ANativeWindow_unlockAndPost(window) == 0 && result == 0;
}

void RenderVideo(Session* s, VideoPicture picture) {
  const auto w = picture.width, h = picture.height;
  std::lock_guard<std::mutex> lock(s->render_mutex);
  if (s->stopping || !s->window || picture.generation != s->video_generation) return;
  const bool size_changed = s->width != w || s->height != h;
  if (picture.IsSurface()) {
    if (picture.RenderSurface(s->window) != 0) return;
    // Keep a consumed token to detach the codec before Surface destruction,
    // monitor switching, or CPU rendering after a software fallback.
    s->surface_picture = picture;
  } else {
    const bool was_surface = s->surface_picture.has_value();
    s->DetachDecoderSurface();
    if (size_changed || was_surface || !s->software_format) {
      s->software_format = ConfigureSoftwareWindow(s->window, picture, kYv12) ? kYv12 : 0;
    }
    // Some gralloc implementations accept YV12 geometry but refuse a CPU lock.
    // Retry the same frame in RGBA and remember the working layout.
    if (s->software_format != kYv12 || !PostSoftwarePicture(s->window, picture, kYv12)) {
      if (s->software_format != WINDOW_FORMAT_RGBA_8888 &&
          !ConfigureSoftwareWindow(s->window, picture, WINDOW_FORMAT_RGBA_8888)) return;
      s->software_format = WINDOW_FORMAT_RGBA_8888;
      if (!PostSoftwarePicture(s->window, picture, s->software_format)) return;
    }
  }
  // The latest-frame worker owns this thread and joins it before peer teardown.
  // Keep it attached across statistics callbacks and detach at thread exit.
  thread_local Environment scope;
  if (size_changed) {
    s->width = w; s->height = h;
    s->Event(5, {{"width", w}, {"height", h}, {"display", s->display.load()}});
  }
  // Measure through display submission, using MiniRTC's calibrated capture clock.
  const auto now = MiniRtcGetSystemTimeMicros(s->controller);
  const double latency = android_controller::VideoLatencyMilliseconds(
      picture.captured_us, picture.received_us, now);
  if (scope.env) {
    scope.env->CallVoidMethod(s->owner, s->frame_method, static_cast<jlong>(++s->frame_id), latency, static_cast<jint>(w), static_cast<jint>(h));
    if (scope.env->ExceptionCheck()) scope.env->ExceptionClear();
  }
}
MiniRtcParams Parameters(Session* s, bool controller) {
  MiniRtcParams p{};
  std::snprintf(p.signal_server_ip, sizeof(p.signal_server_ip), "%s", s->host.c_str());
  std::snprintf(p.log_path, sizeof(p.log_path), "%s", s->log_path.c_str());
  p.signal_server_port = s->port;
  p.hardware_acceleration = true;
  // MediaCodec returns retained Surface buffers; software fallback returns
  // pooled CPU NV12 with the same ownership contract.
  p.native_video_output = controller;
  if (controller) EnableDisplayReception(p);
  p.turn_mode = MiniRtcTurnAutoUdpTcp;
  p.enable_srtp = true;
  p.video_content_type = MiniRtcVideoContentTypeScreenContent;
  p.video_quality = MiniRtcVideoQualityMedium;
  p.video_frame_rate = 30;
  p.video_degradation_preference = MiniRtcVideoDegradationPreferenceMaintainResolution;
  p.on_signal_status = Signal; p.on_connection_status = Connection;
  p.on_signal_message = SignalMessage;
  p.on_net_status_report = Network; p.on_receive_data_buffer = Data;
  p.on_receive_video_frame = Video; p.on_receive_audio_buffer = Audio;
  p.user_id = (controller ? s->controller_login : s->identity_login).c_str();
  p.user_data = controller ? &s->controller_context : &s->identity_context;
  return p;
}
Session* From(jlong handle) { return reinterpret_cast<Session*>(handle); }
} // namespace

extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM* java_vm, void*) {
  vm = java_vm;
  if (MiniRtcSetAndroidJavaVm(java_vm) != 0) return JNI_ERR;
  return JNI_VERSION_1_6;
}
#define JNI_METHOD(name) Java_cn_crossdesk_mobile_NativeSession_##name
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(nGenerateTrustKey)(JNIEnv* env, jclass) {
  try {
    auto seed = mobile_controller::DeviceTrustIdentity::GeneratePrivateKey();
    // The seed is ASCII hex. Avoid a UTF-16 copy that ClearSecret cannot wipe.
    auto result = env->NewStringUTF(seed.c_str());
    mobile_controller::DeviceTrustIdentity::ClearSecret(seed);
    return result;
  } catch (const std::exception&) { return nullptr; }
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(nTrustInfo)(
    JNIEnv* env, jclass, jstring key, jstring device_id) {
  try {
    auto seed = String(env, key);
    // Clean the temporary JNI copy even when key validation fails.
    struct Clean { std::string& value; ~Clean() { mobile_controller::DeviceTrustIdentity::ClearSecret(value); } } clean{seed};
    mobile_controller::DeviceTrustIdentity trust(seed);
    const auto info = json{{"pairing", trust.PairingInfo(String(env, device_id), "CrossDesk Android")},
                           {"fingerprint", trust.Fingerprint()}}.dump();
    return NewJavaStringFromUtf8(env, info);
  } catch (const std::exception&) { return nullptr; }
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nValidAppVersion)(
    JNIEnv* env, jclass, jstring version) {
  return version && env->GetStringUTFLength(version) < 64 &&
         crossdesk::IsValidAppVersion(String(env, version));
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nHasAppUpdate)(
    JNIEnv* env, jclass, jstring version, jbyteArray release_json) {
  if (!release_json) return false;
  const auto size = env->GetArrayLength(release_json);
  if (size <= 0 || size > 256 * 1024) return false;
  std::string data(size, '\0');
  env->GetByteArrayRegion(release_json, 0, size, reinterpret_cast<jbyte*>(data.data()));
  if (env->ExceptionCheck()) return false;
  const auto latest = crossdesk::ParseVersionInfoJSON(data);
  return latest && crossdesk::AvailableAppUpdate(String(env, version), *latest).has_value();
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(nCheckMobileUpdate)(
    JNIEnv* env, jclass, jstring version, jbyteArray release_json) {
  if (!version || !release_json) return nullptr;
  const auto size = env->GetArrayLength(release_json);
  if (size <= 0 || size > 256 * 1024) return nullptr;
  std::string data(size, '\0');
  env->GetByteArrayRegion(release_json, 0, size, reinterpret_cast<jbyte*>(data.data()));
  if (env->ExceptionCheck()) return nullptr;
  const auto result = crossdesk::CheckPlatformAppUpdate(
      String(env, version), data, "android-arm64");
  return result ? NewJavaStringFromUtf8(env, *result) : nullptr;
}
extern "C" JNIEXPORT jlong JNICALL JNI_METHOD(nCreate)(
    JNIEnv* env, jclass, jobject owner, jstring host, jint port, jstring identity,
    jstring log_path, jstring certificates, jstring trust_key, jboolean controller_only) {
  try {
    auto s = std::make_unique<Session>();
    s->owner = env->NewGlobalRef(owner);
    auto cls = env->GetObjectClass(owner);
    s->event_method = env->GetMethodID(cls, "onNativeEvent", "(I[B)V");
    s->cursor_method = env->GetMethodID(cls, "onNativeCursor", "(I[IIIIIFZZIFFFF)V");
    s->audio_method = env->GetMethodID(cls, "onNativeAudio", "([B)V");
    s->frame_method = env->GetMethodID(cls, "onNativeVideoFrame", "(JDII)V");
    auto proxy_field = env->GetFieldID(cls, "signalingProxy", "Ljava/lang/String;");
    if (!proxy_field) return 0;
    auto full = env->GetFieldID(cls, "proxyRemoteSession", "Z");
    if (!full) return 0;
    s->proxy_remote_session = env->GetBooleanField(owner, full);
    auto proxy = static_cast<jstring>(env->GetObjectField(owner, proxy_field));
    if (!proxy || env->ExceptionCheck()) return 0;
    s->proxy = String(env, proxy);
    if (env->ExceptionCheck()) return 0;
    env->DeleteLocalRef(proxy);
    auto cache_field = env->GetFieldID(cls, "cacheDirectory", "Ljava/lang/String;");
    if (!cache_field) return 0;
    auto cache = static_cast<jstring>(env->GetObjectField(owner, cache_field));
    if (!cache || env->ExceptionCheck()) return 0;
    s->cache_directory = String(env, cache);
    env->DeleteLocalRef(cache);
    if (env->ExceptionCheck()) return 0;
    env->DeleteLocalRef(cls);
    s->host = String(env, host); s->port = port;
    s->identity_login = String(env, identity); s->log_path = String(env, log_path);
    auto seed = String(env, trust_key);
    struct Clean { std::string& value; ~Clean() { mobile_controller::DeviceTrustIdentity::ClearSecret(value); } } clean{seed};
    s->trust = std::make_unique<mobile_controller::DeviceTrustIdentity>(seed);
    // The bundle is exported from Android's default TrustManager, never the
    // build machine's certificate store. MiniRTC on Android explicitly
    // loads this path: OpenSSL's default loader ignores SSL_CERT_FILE in an
    // Android app process (AT_SECURE=1). Chain and hostname checks stay enabled.
    const auto bundle = String(env, certificates);
    // An ID-based controller starts after the identity peer has configured TLS.
    if (!controller_only && (bundle.empty() || setenv("SSL_CERT_FILE", bundle.c_str(), 1) != 0))
      throw std::runtime_error("Unable to configure Android trust bundle");
    // MiniRTC's diagnostic log includes login identities. Keep credentials
    // solely in Keystore-backed storage; do not persist its session logging.
    if (MiniRtcConfigureLogging(MiniRtcLogOff, nullptr, nullptr) != 0)
      throw std::runtime_error("Unable to configure MiniRTC logging");
    if (controller_only) return reinterpret_cast<jlong>(s.release());
    auto params = Parameters(s.get(), false);
    s->identity = mobile_controller::CreateIdPeer(params, s->proxy, s->proxy_remote_session,
                                                 s->cache_directory.c_str());
    MiniRtcSetDiagnosticDirectory(s->identity, (std::filesystem::path(s->log_path).parent_path() / "diagnostics").c_str());
    const auto announcement_cache = std::filesystem::path(s->log_path).parent_path() / "announcement_catalog";
    MiniRtcSetAnnouncementCacheDirectory(s->identity, announcement_cache.c_str());
    if (!s->identity || MiniRtcInit(s->identity) != 0) return 0;
    return reinterpret_cast<jlong>(s.release());
  } catch (const std::exception&) { return 0; }
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(diagnosticReport)(
    JNIEnv* env, jclass, jstring directory, jstring host, jint port, jboolean failure) {
  char report[2048]{};
  MiniRtcReadDiagnosticReport(String(env, directory).c_str(), String(env, host).c_str(),
                              port, failure, report, sizeof(report));
  return NewJavaStringFromUtf8(env, report);
}

extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(normalizeProxy)(JNIEnv* env, jclass, jstring input, jboolean full) {
  const auto value = String(env, input);
  char url[MiniRtcSignalingProxyCapacity];
  const auto normalize = full ? MiniRtcNormalizeNetworkProxy : MiniRtcNormalizeSignalingProxy;
  if (normalize(value.data(), value.size(), url, sizeof(url)) != 0) return nullptr;
  return NewJavaStringFromUtf8(env, url);
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(directEndpoint)(JNIEnv* env, jclass, jstring input) {
  auto endpoint = mobile_controller::DirectConnection::Endpoint(String(env, input));
  return NewJavaStringFromUtf8(env, endpoint);
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(isDomainEndpoint)(JNIEnv* env, jclass, jstring input) {
  return mobile_controller::DirectConnection::IsDomain(String(env, input));
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nConnect)(
    JNIEnv* env, jclass, jlong handle, jstring identity, jstring remote, jstring password, jstring expectedKey, jboolean saved, jboolean force_relay, jboolean unlock) {
  auto* s = From(handle);
  if (!s || s->controller) return false;
  s->controller_login = "C-" + String(env, identity);
  s->remote = String(env, remote);
  s->windows_unlock.Start(unlock, s->host, s->port, s->remote);
  s->displays.Reset();
  auto params = Parameters(s, true);
  if (force_relay && s->remote.find(':') == std::string::npos) params.turn_mode = MiniRtcTurnForceUdpTcp;
  s->controller = mobile_controller::CreateIdPeer(params, s->proxy, s->proxy_remote_session,
                                                 s->cache_directory.c_str());
  if (!s->controller) return false;
  MiniRtcSetDiagnosticDirectory(s->controller, (std::filesystem::path(s->log_path).parent_path() / "diagnostics").c_str());
  system_audio::Register(s->controller, kAudioStream);
  MiniRtcAddAudioStream(s->controller, kMicrophoneStream);
  MiniRtcAddDataStream(s->controller, kDataStream, false);
  for (const char* name : {kMouseStream, kKeyboardStream, kControlStream,
                          kCursorImageStream, kClipboardStream, kFileStream, kFileFeedbackStream}) MiniRtcAddDataStream(s->controller, name, true);
  if (s->remote.find(':') != std::string::npos) {
    return s->direct.Start(s->controller, s->remote, String(env, password),
        String(env, expectedKey), saved, [s](MiniRtcConnectionStatus status, const std::string& detail) {
          s->Event(2, {{"status", status}, {"detail", detail}});
        });
  }
  if (MiniRtcInit(s->controller) != 0) return false;
  const auto join = s->remote + "@" + String(env, password);
  return MiniRtcJoinConnection(s->controller, join.c_str()) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nWindowsUnlock)(
    JNIEnv* env, jclass, jlong handle, jstring target, jbyteArray password, jboolean blank) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping || !password) return false;
  const auto size = env->GetArrayLength(password);
  if (size > 1024) return false;
  std::string bytes(size, '\0');
  if (size) env->GetByteArrayRegion(password, 0, size, reinterpret_cast<jbyte*>(bytes.data()));
  const auto packet = env->ExceptionCheck() ? std::string{} :
      s->windows_unlock.Submit(String(env, target), bytes, blank);
  mobile_controller::DeviceTrustIdentity::ClearSecret(bytes);
  return !packet.empty() && MiniRtcSendReliableDataFrame(s->controller, packet.data(), packet.size(),
                                                          kControlStream) == 0;
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nReady)(JNIEnv* env, jclass, jlong handle, jstring version, jbyteArray preferences) {
  auto* s = From(handle); if (!s || !s->controller) return;
  auto action = MakeHostInformation("CrossDesk Android", {}, true, String(env, version), HostPlatform::Android);
  action.display_updates_version = 1;
  action.i.supports_video_codec_status = true;
  action.i.supports_cursor_image = true;
  if (preferences && env->GetArrayLength(preferences) <= 65536) {
    std::string bytes(env->GetArrayLength(preferences), '\0');
    env->GetByteArrayRegion(preferences, 0, bytes.size(), reinterpret_cast<jbyte*>(bytes.data()));
    if (!env->ExceptionCheck())
      ParseDisplayResolutionPreferences(bytes, action.preferred_display_resolutions);
  }
  s->Send(kControlStream, mobile_controller::DeviceTrustIdentity::Advertise(action.to_json()));
  FreeRemoteAction(action);
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nTouch)(
    JNIEnv* env, jclass, jlong handle, jint display, jfloatArray values, jboolean pen, jint focus_request) {
  auto* session = From(handle);
  if (!session || !values) return;
  const int count = env->GetArrayLength(values);
  float points[4 * kMaxTouchContacts];
  const int stride = pen ? 8 : 4;
  if ((pen && count != stride) || count % stride || count > 4 * kMaxTouchContacts) return;
  env->GetFloatArrayRegion(values, 0, count, points);
  RemoteAction frame{};
  frame.type = touch_frame;
  frame.touch_display = display;
  for (int i = 0; i < count; i += stride) {
    TouchContact p{int(points[i]), TouchPhase(int(points[i+1])), points[i+2], points[i+3]};
    if (pen) p.pen = PenSample{points[i+4], int(points[i+5]), int(points[i+6]), int(points[i+7])};
    frame.contacts.push_back(p);
  }
  session->focus_tap.Observe(frame, focus_request);
  session->Send(kMouseStream, frame);
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nPointer)(
    JNIEnv*, jclass, jlong handle, jfloat x, jfloat y, jint flag, jint wheel, jboolean compatibility_click, jint focus_request) {
  auto* s = From(handle); if (!s || flag < 0 || flag > 8) return;
  RemoteAction action{}; action.type = mouse;
  action.m = {std::clamp(x, 0.f, 1.f), std::clamp(y, 0.f, 1.f), wheel, static_cast<MouseFlag>(flag)};
  action.mouse_click_compatibility = compatibility_click;
  s->focus_tap.Observe(action, focus_request);
  s->game_pointer.x = action.m.x; s->game_pointer.y = action.m.y;
  s->NotePointerInput();
  s->TrackMouseButton(flag, Session::ButtonState::absolute_down);
  s->Send(kMouseStream, action);
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(gameLayout)(JNIEnv* env, jclass, jbyteArray request) {
  if (!request) return nullptr;
  std::string bytes(env->GetArrayLength(request), '\0');
  env->GetByteArrayRegion(request, 0, bytes.size(), reinterpret_cast<jbyte*>(bytes.data()));
  if (env->ExceptionCheck()) return nullptr;
  return NewJavaStringFromUtf8(env, mobile_controller::UpdateGameLayout(bytes));
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nGameInput)(
    JNIEnv*, jclass, jlong handle, jint control, jfloat x, jfloat y, jint binding, jboolean relative) {
  if (auto* s = From(handle)) {
    s->game_pointer.relative = relative;
    s->GameEvent(control, x, y, binding);
  }
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nPointerRelative)(
    JNIEnv*, jclass, jlong handle, jint flag, jfloat dx, jfloat dy, jint wheel) {
  auto* s = From(handle); if (!s) return;
  const auto message = android_controller::RelativeMouseAction(flag, dx, dy, wheel);
  if (message.type == ControlType::invalid) return;
  s->NotePointerInput();
  s->TrackMouseButton(flag, Session::ButtonState::relative_down);
  if (!s->GameHoldsMouseButton(flag)) s->Send(kMouseStream, message);
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(matchDisplayResolution)(JNIEnv* env, jclass, jstring request) {
  const auto result = mobile_controller::MatchDisplayResolution(String(env, request));
  return NewJavaStringFromUtf8(env, result);
}

extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(keyboardMapping)(JNIEnv* env, jclass, jstring request) {
  const auto result = mobile_controller::UpdateKeyboardMapping(String(env, request));
  return NewJavaStringFromUtf8(env, result);
}

static void SendKey(Session* s, int key, bool down) {
  RemoteAction action{}; action.type = keyboard;
  action.k = {static_cast<size_t>(key), 0, false, down ? key_down : key_up};
  if (down) s->pressed_keys.insert(key); else s->pressed_keys.erase(key);
  s->Send(kKeyboardStream, action);
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nKey)(JNIEnv*, jclass, jlong handle, jint key, jboolean down) {
  auto* s = From(handle); if (!s) return;
  for (const auto& held : s->physical_keyboard.Held())
    if (KeyChord::Family(held.key_value) == KeyChord::Family(key)) return;
  SendKey(s, key, down);
}

extern "C" JNIEXPORT void JNICALL JNI_METHOD(nPhysicalKey)(
    JNIEnv* env, jclass, jlong handle, jint key, jboolean down, jstring profile, jboolean swap) {
  auto* s = From(handle); if (!s || key <= 0 || key > 255) return;
  for (const auto& edge : s->physical_keyboard.Apply(key, down, String(env, profile), swap))
    SendKey(s, edge.key.key_value, edge.down);
}

extern "C" JNIEXPORT void JNICALL JNI_METHOD(nText)(JNIEnv* env, jclass, jlong handle, jbyteArray bytes) {
  auto* s = From(handle); if (!s || !bytes) return;
  const auto size = env->GetArrayLength(bytes);
  if (size <= 0 || static_cast<size_t>(size) > kMaxTextInputBytes) return;
  RemoteAction action{}; action.type = text_input;
  action.text.resize(size);
  env->GetByteArrayRegion(bytes, 0, size, reinterpret_cast<jbyte*>(action.text.data()));
  if (env->ExceptionCheck() || action.text.find('\0') != std::string::npos) return;
  // Java supplies standard UTF-8, including supplementary Unicode characters.
  s->Send(kKeyboardStream, action);
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nControl)(
    JNIEnv*, jclass, jlong handle, jint type, jint value, jboolean follow) {
  auto* s = From(handle); if (!s) return;
  RemoteAction action{};
  if (type == display_id && (value >= 0 || (follow && value == -1)) && value < kMaxResolutionDisplays) {
    if (!follow && s->displays.Stream(value).empty()) return;
    if (follow || !s->displays.Live()) {
      std::lock_guard<std::mutex> lock(s->render_mutex);
      s->display = value;
      ++s->video_generation;
      s->renderer.Clear();
      s->DetachDecoderSurface();
      s->width = s->height = 0;
    }
    if (follow) return;
    action.type = display_id; action.d = value;
  } else if (type == audio_capture) {
    action.type = audio_capture; action.a = value != 0;
  } else return;
  s->Send(kControlStream, action);
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nMicrophone)(
    JNIEnv*, jclass, jlong handle, jlong request, jboolean windows) {
  auto* s = From(handle);
  if (!s) return;
  if (!request) { s->microphone.Stop(); return; }
  auto id = s->remote.find(':') == std::string::npos ? s->remote : s->direct.RemotePeerId();
  s->microphone.Start(s->controller, std::move(id), request, windows,
      [s](uint32_t id, bool sharing, const char* error) {
        s->Event(12, {{"request", id}, {"sharing", sharing}, {"error", error}});
      });
}
extern "C" JNIEXPORT jint JNICALL JNI_METHOD(nTickMicrophone)(JNIEnv*, jclass, jlong handle) {
  auto* s = From(handle);
  if (!s) return 0;
  s->microphone.Tick();
  return s->microphone.pending() ? s->microphone.pollDelayMs() : 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nVideoSettings)(
    JNIEnv*, jclass, jlong handle, jint quality, jint rate, jint preference, jlong request_id) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping || request_id < 0 || request_id > UINT32_MAX) return false;
  const auto data = android_controller::VideoSettingsMessage(quality, rate, preference, static_cast<uint32_t>(request_id));
  if (data.empty()) return false;
  return MiniRtcSendReliableDataFrame(s->controller, data.data(), data.size(), kControlStream) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nDisconnectLock)(JNIEnv*, jclass, jlong handle, jlong request_id) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping || request_id <= 0 || request_id > UINT32_MAX) return false;
  const auto data = mobile_controller::DisconnectLockMessage(static_cast<uint32_t>(request_id));
  return MiniRtcSendReliableDataFrame(s->controller, data.data(), data.size(), kControlStream) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nDisplayResolution)(
    JNIEnv* env, jclass, jlong handle, jint display_id, jstring display_key,
    jint width, jint height, jlong request_id, jboolean virtual_follow, jint viewport_scale,
    jint scale_percent) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping || request_id <= 0 || request_id > UINT32_MAX) return false;
  return SendDisplayAction(s->controller, s->displays, mobile_controller::DisplayResolutionAction(
      display_id, String(env, display_key), width, height, static_cast<uint32_t>(request_id),
      virtual_follow, viewport_scale, scale_percent));
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nSecureAttention)(JNIEnv*, jclass, jlong handle) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping) return false;
  const auto data = android_controller::SecureAttentionMessage();
  return MiniRtcSendReliableDataFrame(s->controller, data.data(), data.size(), kControlStream) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nPrivacy)(
    JNIEnv*, jclass, jlong handle, jint flag, jboolean block_input) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping) return false;
  const auto data = android_controller::PrivacyMessage(flag, block_input);
  return !data.empty() &&
      MiniRtcSendReliableDataFrame(s->controller, data.data(), data.size(), kControlStream) == 0;
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nFileDirectory)(JNIEnv* env, jclass, jlong handle, jstring directory) {
  auto* s = From(handle); if (s) s->files.SetDirectory(String(env, directory));
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nSendFile)(JNIEnv* env, jclass, jlong handle, jstring path, jbyteArray name) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping || !name) return false;
  const auto size = env->GetArrayLength(name);
  if (!size || size > UINT16_MAX) return false;
  std::string label(size, '\0');
  env->GetByteArrayRegion(name, 0, size, reinterpret_cast<jbyte*>(label.data()));
  return !env->ExceptionCheck() && s->files.Start(String(env, path), label);
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nFileBrowser)(
    JNIEnv* env, jclass, jlong handle, jbyteArray bytes, jboolean incoming, jboolean supported) {
  auto* s = From(handle);
  if (!s || s->stopping) return;
  s->browser.SetSupported(supported);
  if (!bytes) { s->browser.Pause(); return; }
  std::string data(env->GetArrayLength(bytes), '\0');
  env->GetByteArrayRegion(bytes, 0, data.size(), reinterpret_cast<jbyte*>(data.data()));
  if (env->ExceptionCheck()) return;
  if (incoming) s->browser.Handle(data);
  else s->browser.Command(data);
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nPumpFiles)(JNIEnv*, jclass, jlong handle) {
  auto* s = From(handle);
  if (!s || s->stopping) return false;
  s->Send(kKeyboardStream, s->physical_keyboard.Heartbeat(s->game));
  s->browser.Tick();
  s->files.Pump();
  return s->files.Sending();
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nAnnouncementRequest)(
    JNIEnv* env, jclass, jlong handle, jbyteArray data) {
  auto* s = From(handle);
  if (!s || !s->identity || s->stopping || !data) return false;
  const auto size = env->GetArrayLength(data);
  if (size <= 0 || size > 4096) return false;
  std::string bytes(size, '\0');
  env->GetByteArrayRegion(data, 0, size, reinterpret_cast<jbyte*>(bytes.data()));
  if (env->ExceptionCheck()) return false;
  auto message = json::parse(bytes, nullptr, false);
  if (!message.is_object() || !message.contains("type") ||
      !message["type"].is_string() || message["type"] != "announcements_list") return false;
  return MiniRtcSendSignalMessage(s->identity, bytes.data(), bytes.size()) == 0;
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(nWake)(
    JNIEnv* env, jclass, jlong handle, jstring self, jstring command) {
  auto* s = From(handle);
  // The single RTC executor owns LAN requests across signaling reconnects.
  // Only a live identity session can sign or receive a relay request.
  static mobile_controller::MobileWake local;
  if (s && s->stopping) s = nullptr;
  auto& wake = s ? s->wake : local;
  const auto result = wake.Run(String(env, command), String(env, self),
      s ? s->trust.get() : nullptr, [s](const std::string& bytes) {
        return s && s->identity && MiniRtcSendSignalMessage(s->identity, bytes.data(), bytes.size()) == 0;
      });
  return NewJavaStringFromUtf8(env, result);
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nPresenceRequest)(
    JNIEnv* env, jclass, jlong handle, jbyteArray data) {
  auto* s = From(handle);
  if (!s || !s->identity || s->stopping || !data) return false;
  const auto size = env->GetArrayLength(data);
  if (size <= 0 || size > 4096) return false;
  std::string bytes(size, '\0');
  env->GetByteArrayRegion(data, 0, size, reinterpret_cast<jbyte*>(bytes.data()));
  if (env->ExceptionCheck()) return false;
  auto message = json::parse(bytes, nullptr, false);
  if (!message.is_object() || !message.contains("type") || !message["type"].is_string() ||
      message["type"] != "recent_connections_presence" ||
      !message.contains("user_id") || !message["user_id"].is_string() ||
      !message.contains("devices") || !message["devices"].is_array() ||
      !message.contains("subscribe") || message["subscribe"] != true) return false;
  return MiniRtcSendSignalMessage(s->identity, bytes.data(), bytes.size()) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nClipboard)(
    JNIEnv* env, jclass, jlong handle, jbyteArray data) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping || !data) return false;
  const auto size = env->GetArrayLength(data);
  if (!size || size > static_cast<int>(kMaxClipboardBytes)) return false;
  std::string bytes(size, '\0');
  env->GetByteArrayRegion(data, 0, size, reinterpret_cast<jbyte*>(bytes.data()));
  if (env->ExceptionCheck() || bytes.find('\0') != std::string::npos) return false;
  const auto id = s->remote.find(':') == std::string::npos ? s->remote : s->direct.RemotePeerId();
  return !id.empty() && MiniRtcSendReliableDataFrameToPeer(
      s->controller, bytes.data(), bytes.size(), kClipboardStream, id.data(), id.size()) == 0;
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nSurface)(JNIEnv* env, jclass, jlong handle, jobject surface) {
  if (auto* s = From(handle)) s->Surface(env, surface);
}

extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nRefreshWaitingVideo)(JNIEnv*, jclass, jlong handle) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping) return false;
  {
    std::lock_guard lock(s->render_mutex);
    // Width is published only after a frame reaches this surface. It is reset
    // on both surface replacement and monitor selection.
    if (!s->window || s->width != 0) return false;
  }
  const auto id = s->remote.find(':') == std::string::npos ? s->remote : s->direct.RemotePeerId();
  const auto stream = s->displays.Stream(s->display.load());
  if (stream.empty()) return false;
  MiniRtcRequestRemoteVideoKeyFrame(s->controller, id.data(), id.size(), stream.c_str());
  return true;
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nVerifySignaling)(JNIEnv*, jclass, jlong handle, jboolean after_background) {
  auto* session = From(handle);
  const auto verify = after_background ? MiniRtcResumeSignal : MiniRtcVerifySignal;
  if (session->identity) verify(session->identity);
  if (session->controller && session->remote.find(':') == std::string::npos)
    verify(session->controller);
}

extern "C" JNIEXPORT void JNICALL JNI_METHOD(nDestroy)(JNIEnv*, jclass, jlong handle) { delete From(handle); }
