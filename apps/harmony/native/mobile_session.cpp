#include "mobile_session.h"
#include "media.h"
#include "audio.h"
#include "key_mapping.h"
#include <app_version.h>
#include <system_audio_stream.h>
#include <mobile_controller_protocol.h>
#include <mobile_game_input.h>
#include <mobile_game_layout.h>
#include <mobile_keyboard_mapping.h>
#include <mobile_id_proxy.h>
#include <mobile_cursor_presentation.h>
#include <mobile_focus_tap.h>
#include <mobile_device_trust.h>
#include <mobile_wake.h>
#include <mobile_windows_unlock.h>
#include <mobile_direct_connection.h>
#include <mobile_file_transfer_session.h>
#include <mobile_file_browser.h>
#include <mobile_video_timing.h>
#include <web_clipboard_protocol.h>
#include <display_receiver.h>
#include <first_frame_retry.h>
#include <display_resolution_preferences.h>
#include <libyuv.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <set>
#include <string_view>

namespace crossdesk::harmony {
namespace {
using json = nlohmann::json;
using Clock = std::chrono::steady_clock;
// A separate controller-only entry point. No Capture, Input, AddVideoStream,
// host input handler or screen-recording authorization exists in this session.
class MobileSession {
 public:
  MobileSession() : renderer_([this](const uint8_t* pixels, int w, int h, uint64_t captured,
                                    uint64_t received, uint64_t generation, uint64_t surface) {
    const auto session = session_.load(), connection = connection_.load();
    const int display = display_.load();
    // A surface change invalidates the generation before publishing its new epoch.
    const auto surface_epoch = surface_epoch_.load();
    if (!connected_ || generation != video_generation_) return;
    rendered_generation_ = generation;
    const auto now = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
    // MiniRTC uses its own monotonic clock; the offset is sampled on its worker.
    const double latency = mobile_controller::VideoLatencyMilliseconds(captured, received, now + clock_offset_);
    Event({{"type", "frame"}, {"width", w}, {"height", h}, {"latency", latency}, {"frame", ++frame_id_},
           {"displayId", display}, {"videoGeneration", generation}, {"surfaceEpoch", surface_epoch},
           {"session", session}, {"connection", connection}}, true);
    std::string path;
    uint64_t preview_epoch;
    { std::lock_guard lock(preview_mutex_); path.swap(preview_path_); preview_epoch = preview_epoch_; }
    if (path.empty()) return;
    if (!pixels) {
      // The image service can sample this video-only XComponent on demand.
      Event({{"type", "preview"}, {"path", path}, {"surface", std::to_string(surface)}, {"ok", true},
             {"displayId", display}, {"videoGeneration", generation}, {"session", session}, {"connection", connection}}, true);
      return;
    }
    // Only the decoded video is sampled, never the device screen or controls.
    // Downscale YUV first: a 4K/8K desktop must not allocate a full-size RGBA copy on a phone.
    std::vector<uint8_t> scaled(640 * 360 * 3 / 2), preview(640 * 360 * 4);
    const int cw = std::min(w, (h * 16 / 9) & ~1), ch = std::min(h, (w * 9 / 16) & ~1);
    const int left = ((w-cw)/2)&~1, top = ((h-ch)/2)&~1;
    bool ok = cw > 0 && ch > 0 && libyuv::NV12Scale(pixels+size_t(top)*w+left,w,
      pixels+size_t(w)*h+size_t(top/2)*w+left,w,cw,ch,scaled.data(),640,
      scaled.data()+640*360,640,640,360,libyuv::kFilterBilinear) == 0;
    if (ok) ok = libyuv::NV12ToABGR(scaled.data(),640,scaled.data()+640*360,640,preview.data(),640*4,640,360) == 0;
    std::lock_guard lock(preview_mutex_);
    if (ok && connected_ && generation == video_generation_ && preview_epoch == preview_epoch_) {
      std::ofstream out(path, std::ios::binary | std::ios::trunc);
      out.write(reinterpret_cast<const char*>(preview.data()), preview.size()); out.close(); ok = bool(out);
    } else ok = false;
    if (!ok) std::remove(path.c_str());
    Event({{"type", "preview"}, {"path", path}, {"ok", ok}, {"displayId", display}, {"videoGeneration", generation},
           {"session", session}, {"connection", connection}}, true);
  }), worker_([this] { Run(); }) {}
  ~MobileSession() {
    { std::lock_guard lock(queue_mutex_); stopping_ = true; pending_.clear(); ready_.notify_one(); }
    worker_.join();
  }
  void Queue(std::function<void()> fn) {
    std::lock_guard lock(queue_mutex_);
    if (!stopping_ && pending_.size() < 8192) { pending_.push_back(std::move(fn)); ready_.notify_one(); }
  }
  void Command(std::string text) { Queue([this, text = std::move(text)] { Execute(json::parse(text)); }); }
  std::string Poll() {
    std::lock_guard lock(events_mutex_);
    polled_bitmap_ = std::move(queued_bitmap_);
    if (events_.empty()) return "[]";
    auto value = events_.dump(-1, ' ', false, json::error_handler_t::replace); events_ = json::array(); return value;
  }
  std::shared_ptr<const std::vector<uint8_t>> CursorPixels() {
    std::lock_guard lock(events_mutex_);
    if (!polled_bitmap_) return {};
    return {polled_bitmap_, &polled_bitmap_->rgba};
  }
 private:
  struct Context { MobileSession* owner; bool controller; uint64_t generation; };
  bool Event(json value, bool controller = false,
             std::shared_ptr<const CapturedCursorImage> bitmap = {}) {
    if (!value.contains("session")) value["session"] = session_.load();
    if (controller && !value.contains("connection")) value["connection"] = connection_.load();
    std::lock_guard lock(events_mutex_);
    // Coalesce high-frequency samples, never displace identity/password or terminal events.
    if (value["type"] == "frame") value["latencyCount"] = value["latency"].get<double>() >= 0 ? 1 : 0;
    if (value["type"] == "frame" || value["type"] == "network" ||
        value["type"] == "cursor" || value["type"] == "cursorPosition") {
      for (auto it = events_.begin(); it != events_.end();) {
        if ((*it)["type"] == value["type"]) {
          if (value["type"] == "frame" && (*it)["session"] == value["session"] &&
              (*it)["connection"] == value["connection"] && (*it)["videoGeneration"] == value["videoGeneration"]) {
            const int previous = it->value("latencyCount", 0), count = value["latencyCount"];
            if (previous + count > 0) value["latency"] =
              (it->value("latency", 0.) * previous + value["latency"].get<double>() * count) / (previous + count);
            value["latencyCount"] = previous + count;
          }
          it = events_.erase(it);
        } else ++it;
      }
    }
    if (value["type"] == "file") {
      // Replace only intermediate samples of this transfer. Final results must
      // survive a slow UI poll so the next queued file can start.
      for (auto it = events_.rbegin(); it != events_.rend(); ++it) {
        if ((*it)["type"] != "file" || (*it)["session"] != value["session"] ||
            (*it)["connection"] != value["connection"] || (*it)["sending"] != value["sending"] ||
            (*it)["fileId"] != value["fileId"]) continue;
        const double progress = it->value("progress", -1.0);
        if (progress < 0 || progress >= 1) break;
        *it = std::move(value);
        return true;
      }
    }
    if (events_.size() >= 1024) return false;
    if (value["type"] == "cursor") queued_bitmap_ = std::move(bitmap);
    events_.push_back(std::move(value));
    return true;
  }
  bool Current(bool controller, uint64_t generation) const {
    return generation == (controller ? connection_.load() : session_.load());
  }
  template<typename F> static void Dispatch(void* user, F fn) {
    auto* c = static_cast<Context*>(user); auto* self = c->owner;
    self->Queue([self, controller = c->controller, generation = c->generation, fn] {
      if (self->Current(controller, generation)) fn(self, controller);
    });
  }
  static void Signal(MiniRtcSignalStatus status, const char*, size_t, void* user) {
    Dispatch(user, [status](MobileSession* s, bool controller) {
      if (!controller) {
        s->online_ = status == MiniRtcSignalConnected;
        if (s->signal_status_ != status) {
          ++s->signal_generation_;
          if (s->signal_status_ == MiniRtcSignalConnected) s->signal_started_ = Clock::now();
        }
        s->signal_status_ = status;
        if (s->online_) {
          constexpr char info[] = R"({"type":"client_info","version":"harmony-mobile","platform":"harmonyos"})";
          MiniRtcSendSignalMessage(s->identity_, info, sizeof(info)-1);
        }
      }
      s->Event({{"type", "signal"}, {"controller", controller}, {"status", status},
                {"generation", s->signal_generation_}, {"id", s->login_.substr(0, s->login_.find('@'))}});
      if (controller && !s->connected_ && status >= MiniRtcSignalFailed &&
          status != MiniRtcSignalReconnecting && status != MiniRtcSignalServerRestarting)
        s->Disconnect("远程会话信令连接失败");
    });
  }
  static void SignalMessage(const char* data, size_t size, void* user) {
    if (!data || size > 1024*1024) return;
    const auto value = json::parse(data, data+size, nullptr, false);
    if (!value.is_object()) return;
    Dispatch(user, [value](MobileSession* s, bool controller) {
      const auto type = value.value("type", "");
      if (controller) {
        if (type == "join_delivery" || value.value("error_code", "") == "REMOTE_UNRESPONSIVE")
          s->Event({{"type", "joinDelivery"}, {"text", value.value("status", "")}}, true);
        return;
      }
      if (!s->online_) return;
      if (type == "wake_device_result") s->wake_.Receive(value.dump());
      else if (type == "announcements" || type == "announcements_changed" || type == "presence" || type == "presence_update")
        s->Event({{"type", "signalMessage"}, {"message", value}, {"generation", s->signal_generation_}});
    });
  }
  static void Connection(MiniRtcConnectionStatus status, const char* id, size_t size, void* user) {
    auto* context = static_cast<Context*>(user);
    if (context->controller && context->owner->direct_.Status(status)) return;
    ReportConnection(status, std::string(id ? id : "", id ? size : 0), user);
  }
  static void ReportConnection(MiniRtcConnectionStatus status,
                               const std::string& remote, void* user,
                               const std::string& detail = {}) {
    Dispatch(user, [status, remote, detail](MobileSession* s, bool controller) {
      if (!controller) {
        // Defense in depth if a server tries to attach a guest to our identity.
        if (status == MiniRtcConnectionConnected && s->identity_)
          MiniRtcDisconnectPeerConnection(s->identity_, s->login_.substr(0,s->login_.find('@')).c_str(), remote.c_str());
        return;
      }
      s->Event({{"type", "connection"}, {"status", status}, {"detail", detail}},
               true);
      if (status == MiniRtcConnectionConnected && !s->connected_) {
        s->connecting_ = false;
        s->connected_ = true;
        s->first_frame_retry_ = {};
        auto info = MakeHostInformation("CrossDesk HarmonyOS Mobile", {}, true, s->version_, HostPlatform::HarmonyOS);
        info.i.supports_video_codec_status = true;
        info.i.supports_cursor_image = true;
        info.display_updates_version = 1;
        info.preferred_display_resolutions = s->preferred_display_resolutions_;
        const auto message = mobile_controller::DeviceTrustIdentity::Advertise(info.to_json());
        MiniRtcSendReliableDataFrame(s->controller_, message.data(), message.size(), kControlStream);
        FreeRemoteAction(info);
        s->UpdateAudioPlayback();
      } else if (status >= MiniRtcConnectionDisconnected)
        s->Disconnect("");
    });
  }
  static void Network(const char* id, size_t size, MiniRtcTraversalMode mode, const MiniRtcNetTrafficStats* stats,
                      const char*, size_t, void* user) {
    if (mode == MiniRtcTraversalUnknown && id && size) {
      const std::string login(id, size);
      Dispatch(user, [login](MobileSession* s, bool controller) {
        if (!controller) {
          // Reconnect reports may contain only the public ID. Never replace a
          // usable ID@password with that public-only report (same as Android).
          if (login.find('@') != std::string::npos || s->login_.rfind(login + "@", 0) != 0) s->login_ = login;
          s->Event({{"type", "identity"}, {"identity", s->login_}});
        }
      });
    } else if (stats) {
      auto report = mobile_controller::NetworkReport(*stats, mode);
      Dispatch(user, [report](MobileSession* s, bool controller) {
        if (controller && s->connected_) s->Event({{"type", "network"}, {"report", report}}, true);
      });
    }
  }
  static void Data(const char* data, size_t size, const char* sender, size_t sender_size, const char* stream, size_t length, void* user) {
    if (!data || !stream || size > 1024*1024) return;
    const std::string bytes(data,size), name(stream,length);
    Dispatch(user, [bytes,name,source = sender ? std::string(sender, sender_size) : std::string()](MobileSession* s, bool controller) {
      // The data channel can deliver host information/file chunks before the
      // local ICE Connected notification. Keep those authenticated packets.
      if (!controller || (!s->connected_ && !s->connecting_)) return;
      if (name == kFileStream && s->files_) s->files_->Receive(bytes.data(), bytes.size());
      else if (name == kFileFeedbackStream && s->files_) s->files_->Ack(bytes.data(), bytes.size());
      else if (name == kClipboardStream && !s->view_only_ && web_clipboard::ValidText(bytes, kMaxClipboardBytes))
        s->Event({{"type", "clipboard"}, {"text", bytes}}, true);
      else if (name == kMouseStream || name == kCursorImageStream) {
        if (bytes.size() > kMaxCursorImageBase64 + 1024) return;
        RemoteAction action{};
        if (action.from_json(bytes)) {
          if (action.type == cursor_image) {
            s->cursor_.Store(action.cursor_bitmap);
            s->PublishCursor();
          } else if (name == kMouseStream && action.type == cursor_state && s->cursor_.Observe(action.cs)) {
            s->PublishCursor();
          }
          FreeRemoteAction(action);
        }
      } else if (name == kControlStream) {
        if (s->browser_ && mobile_controller::MobileFileBrowser::MayHandle(bytes)) {
          s->browser_->Handle(bytes);
          return;
        }
        if (s->trust_) {
          const auto response = s->windows_unlock_.Handle(bytes, *s->trust_,
              s->login_.substr(0, s->login_.find('@')), "CrossDesk HarmonyOS Mobile", s->direct_);
          if (!response.reply.empty())
            MiniRtcSendReliableDataFrame(s->controller_, response.reply.data(), response.reply.size(), kControlStream);
          if (!response.event.empty())
            s->Event({{"type", "windowsUnlock"}, {"state", response.event}, {"target", response.target},
                      {"blank", response.allow_blank}}, true);
          if (response.consumed) return;
        }
        RemoteAction action{};
        if (action.from_json(bytes)) {
          if (action.type == microphone_status) {
            s->microphone_.Reply(source, action.microphone);
            return;
          }
          if (action.type == host_infomation) {
            if (!s->displays_.Update(action)) { FreeRemoteAction(action); return; }
            if (!IsValidAppVersion(action.i.app_version)) action.i.app_version[0] = '\0';
            if (s->browser_) s->browser_->SetSupported(action.i.supports_file_browser);
            s->microphone_windows_ = action.i.platform == HostPlatform::Windows;
            // The initial audio request can precede host admission.
            s->UpdateAudioPlayback();
            s->game_pointer_.relative = action.i.supports_relative_mouse;
            s->cursor_.platform = action.i.platform;
            s->PublishCursor();
          }
          auto value = json::parse(action.to_json());
          if (action.type == host_infomation) {
            auto offer = mobile_controller::MobileWake::Offer(bytes);
            if (!offer.empty()) value["host_info"]["wake_on_lan"] = json::parse(offer);
          }
          FreeRemoteAction(action);
          s->Event({{"type", "data"}, {"message", value}}, true);
        }
      }
    });
  }
  static void Video(const MiniRtcVideoFrame* frame, const char*, size_t, const char* stream, size_t size, void* user) {
    auto* c = static_cast<Context*>(user); auto* s = c->owner;
    const auto generation = s->video_generation_.load();
    if (c->controller && c->generation == s->connection_ && s->connected_ && !s->suspended_ && frame && stream &&
        std::string_view(stream,size) == s->displays_.Stream(s->display_) &&
        s->displays_.AcceptFrame(std::string_view(stream,size))) s->renderer_.Video(*frame, generation);
  }
  static void Audio(const char* data, size_t size, const char*, size_t, const char* stream, size_t length, void* user) {
    if (!system_audio::IsSystemStream(stream, length)) return;
    auto* c = static_cast<Context*>(user); auto* s = c->owner;
    if (c->controller && c->generation == s->connection_ && s->connected_ && !s->muted_ && !s->suspended_) s->audio_.Push(data,size);
  }
  MiniRtcParams Parameters(bool controller) {
    MiniRtcParams p{};
    std::snprintf(p.signal_server_ip,sizeof(p.signal_server_ip),"%s",server_.c_str());
    std::snprintf(p.log_path,sizeof(p.log_path),"%s",logs_.c_str());
    p.signal_server_port = port_; p.enable_srtp = true; p.turn_mode = MiniRtcTurnAutoUdpTcp;
    p.video_content_type = MiniRtcVideoContentTypeScreenContent; p.video_quality = MiniRtcVideoQualityMedium; p.video_frame_rate = 30;
    p.video_degradation_preference = MiniRtcVideoDegradationPreferenceMaintainResolution;
    p.hardware_acceleration = true;
    p.native_video_output = controller;
    if (controller) EnableDisplayReception(p);
    p.user_id = controller ? controller_login_.c_str() : login_.c_str();
    p.user_data = controller ? control_context_.get() : identity_context_.get();
    p.on_signal_status = Signal; p.on_signal_message = SignalMessage; p.on_connection_status = Connection;
    p.on_net_status_report = Network; p.on_receive_data_buffer = Data; p.on_receive_video_frame = Video; p.on_receive_audio_buffer = Audio;
    return p;
  }
  void Send(const RemoteAction& action, const char* stream = kControlStream) {
    if (!controller_) return;
    // Includes the periodic keyboard-state packet, even when no keys are held.
    if (view_only_ && (std::string_view(stream) == kKeyboardStream || std::string_view(stream) == kMouseStream)) return;
    SendDisplayAction(controller_, displays_, action, stream);
  }
  void UpdateAudioPlayback() {
    if (!connected_) return;
    const bool listening = !muted_ && !suspended_;
    RemoteAction audio{};
    audio.type = audio_capture;
    audio.a = listening;
    Send(audio);
    if (listening) audio_.Start();
    else audio_.Stop();
  }
  void GameEvent(mobile_controller::GameControl control, float x = 0, float y = 0, int binding = 0) {
    game_.Update(control, x, y, binding, game_pointer_, [this](const RemoteAction& action) {
      Send(action, action.type == mouse ? kMouseStream : kKeyboardStream);
    });
  }
  void Release() {
    focus_tap_.Reset();
    GameEvent(mobile_controller::GameControl::reset);
    for (int key : keys_) { RemoteAction a{}; a.type=keyboard; a.k={size_t(key),0,false,key_up}; Send(a,kKeyboardStream); }
    for (int i=0;i<3;i++) if (buttons_ & (1u<<i)) {
      RemoteAction a{}; a.type=mouse; a.m={game_pointer_.x,game_pointer_.y,0,static_cast<MouseFlag>(2+i*2)}; Send(a,kMouseStream);
    }
    keys_.clear(); keyboard_mapping_.Reset(); buttons_=0;
  }
  void CancelPreview() {
    std::lock_guard lock(preview_mutex_); preview_path_.clear(); ++preview_epoch_;
    std::error_code error;
    if (preview_directory_.empty()) return;
    for (const auto& file : std::filesystem::directory_iterator(preview_directory_, error)) {
      const auto name = file.path().filename().string();
      if (name.rfind("preview-", 0) == 0 && file.path().extension() == ".rgba") std::filesystem::remove(file.path(), error);
    }
  }
  void Disconnect(const std::string& reason) {
    const bool active = controller_ != nullptr;
    cursor_ = {};
    published_shape_ = RemoteCursorShape::default_cursor;
    published_position_ = {};
    published_bitmap_.reset();
    microphone_.Stop();
    Release(); game_pointer_ = {}; connected_=false; connecting_=false;
    renderer_.Clear(++video_generation_);
    CancelPreview();
    if (controller_) {
      if (remote_.find(':') != std::string::npos) direct_.Stop();
      else MiniRtcLeaveConnection(controller_,remote_.c_str());
      MiniRtcDestroyPeer(&controller_);
    }
    browser_.reset(); files_.reset(); audio_.Stop();
    preferred_display_resolutions_.clear();
    if (active) Event({{"type","ended"},{"reason",reason}},true);
    displays_.Reset();
    ++connection_; display_=0; frame_id_=0;
  }
  void Stop() {
    Disconnect(""); online_=false;
    if (identity_) MiniRtcDestroyPeer(&identity_);
    ++session_; login_.clear(); signal_status_=-1;
    trust_.reset();
  }
  void Execute(const json& v) {
    const auto op=v.at("op").get<std::string>();
    if (op=="start") {
      Stop(); session_=v.at("session").get<uint64_t>();
      trust_=std::make_unique<mobile_controller::DeviceTrustIdentity>(v.at("trustKey").get_ref<const std::string&>());
      server_=v.at("server").get<std::string>(); port_=v.at("port").get<int>();
      proxy_=v.value("proxy", "");
      full_proxy_=v.value("fullProxy", false);
      logs_=v.at("logs").get<std::string>(); login_=v.value("identity",""); version_=v.value("version","0.1.0");
      const auto roots=v.at("certificates").get<std::string>(); directory_=v.at("directory").get<std::string>();
      preview_directory_=v.at("previewDirectory").get<std::string>();
      if (server_.empty()||server_.size()>=256||server_.find('@')!=std::string::npos||port_<1||port_>65535||
          logs_.size()>=256||roots.empty()||directory_.empty()) throw std::runtime_error("Invalid configuration");
      setenv("SSL_CERT_DIR",roots.c_str(),1);
      if (MiniRtcConfigureLogging(MiniRtcLogOff, nullptr, nullptr) != 0)
        throw std::runtime_error("Unable to configure MiniRTC logging");
      identity_context_=std::make_unique<Context>(Context{this,false,session_});
      auto p=Parameters(false);
      // MobileController supplies the app cache directory as the log root.
      identity_=mobile_controller::CreateIdPeer(p, proxy_, full_proxy_, logs_.c_str());
      signal_started_=Clock::now();
      MiniRtcSetDiagnosticDirectory(identity_, (directory_ + "/diagnostics").c_str());
      MiniRtcSetAnnouncementCacheDirectory(identity_, (directory_ + "/announcement_catalog").c_str());
      if (!identity_||MiniRtcInit(identity_)!=0) { throw std::runtime_error("Identity initialization failed"); }
    } else if (op=="stop") Stop();
    else if (op=="version") {
      const auto body=v.at("body").get<std::string>(), current=v.value("version","");
      const bool local=v.value("local",false);
      std::optional<std::string> result;
      if (local) result=CheckPlatformAppUpdate(current,body,"harmony-arm64");
      else if (const auto release=ParseVersionInfoJSON(body)) result=AvailableAppUpdate(current,*release).value_or("");
      Event({{"type","version"},{"request",v.at("request")},{"ok",result.has_value()},{"latest",result.value_or("")}});
    } else if (op=="surface") {
      const auto id = std::stoull(v.at("id").get<std::string>());
      const auto epoch = v.at("surfaceEpoch").get<uint64_t>();
      if (surface_id_ == id && surface_epoch_ == epoch) return;
      const auto generation = ++video_generation_;
      surface_id_ = id;
      surface_epoch_ = epoch;
      renderer_.Surface(id, generation);
      first_frame_retry_ = {};
    } else if (op=="connect") {
      const auto target = v.at("remote").get<std::string>();
      const bool direct = target.find(':') != std::string::npos;
      if (!trust_ || (!direct && (!online_ || login_.empty()))) throw std::runtime_error("Not signed in");
      Disconnect(""); connection_=v.at("connection").get<uint64_t>();
      view_only_ = v.value("viewOnly", false);
      windows_unlock_.Start(!view_only_ && v.value("windowsUnlock", false), server_, port_, target);
      ReadDisplayResolutionPreferences(v.value("displayResolutions", json::array()), preferred_display_resolutions_);
      remote_=target; const auto password=v.at("password").get<std::string>();
      if ((!direct && (remote_.size()!=9 || !std::all_of(remote_.begin(),remote_.end(),::isdigit))) ||
          password.size()>128 || password.find('@')!=std::string::npos)
        throw std::runtime_error("Invalid remote credentials");
      muted_=v.value("muted", false); suspended_=false; controller_login_="C-"+login_.substr(0,login_.find('@'));
      control_context_=std::make_unique<Context>(Context{this,true,connection_});
      auto p=Parameters(true);
      if (!direct && v.value("forceRelay", false)) p.turn_mode = MiniRtcTurnForceUdpTcp;
      controller_=direct ? MiniRtcCreatePeer(&p) : mobile_controller::CreateIdPeer(p, proxy_, full_proxy_, logs_.c_str());
      if (!direct) MiniRtcSetDiagnosticDirectory(controller_, (directory_ + "/diagnostics").c_str());
      connecting_=true; connection_started_=Clock::now();
      if (!controller_) throw std::runtime_error("Peer creation failed");
      system_audio::Register(controller_, kAudioStream);
      MiniRtcAddAudioStream(controller_,kMicrophoneStream);
      MiniRtcAddDataStream(controller_,kDataStream,false);
      for (auto stream : {kMouseStream,kCursorImageStream,kKeyboardStream,kControlStream,kClipboardStream,kFileStream,kFileFeedbackStream})
        MiniRtcAddDataStream(controller_,stream,true);
      files_=std::make_unique<mobile_controller::FileTransferSession>(
        [this](const char* stream,const char* data,size_t size) { return controller_?MiniRtcSendReliableDataFrame(controller_,data,size,stream):-1; },
        [this](uint32_t id, const std::string& name, double progress, bool sending, const std::string& path) {
          Event({{"type","file"},{"fileId",id},{"name",name},{"progress",progress},
                 {"sending",sending},{"path",path}}, true);
        });
      files_->SetDirectory(directory_+"/received");
      browser_ = std::make_unique<mobile_controller::MobileFileBrowser>(*files_,
          [this](const std::string& data) {
            return connected_ && controller_ &&
                MiniRtcSendReliableDataFrame(controller_, data.data(), data.size(), kControlStream) == 0;
          },
          [this](const std::string& event) {
            Event({{"type", "browser"}, {"browser", json::parse(event)}}, true);
          });
      if (direct) {
        if (!direct_.Start(controller_, remote_, password,
                           v.value("expectedKey", ""), v.value("saved", false),
                           [context = control_context_.get()](
                               auto status, const std::string& detail) {
                             ReportConnection(status, {}, context, detail);
                           }))
          Disconnect("无法发起连接");
      } else if (MiniRtcInit(controller_)!=0||MiniRtcJoinConnection(controller_,(remote_+"@"+password).c_str())!=0) Disconnect("无法发起连接");
    } else if (op=="verifySignaling" || op=="resumeSignaling") {
      if (v.at("session").get<uint64_t>() != session_) return;
      const auto verify = op=="resumeSignaling" ? MiniRtcResumeSignal : MiniRtcVerifySignal;
      if (identity_) verify(identity_);
      if (controller_ && remote_.find(':') == std::string::npos) verify(controller_);
    } else if (op=="disconnect") Disconnect("");
    else if (op=="release") Release();
    else if (op=="wake") {
      const auto session = v.at("session").get<uint64_t>();
      const bool active = session == session_ && identity_;
      auto result = wake_.Run(v.at("message").dump(), active ? login_.substr(0, login_.find('@')) : "",
          active ? trust_.get() : nullptr, [this, active](const std::string& bytes) {
            return active && online_ && MiniRtcSendSignalMessage(identity_, bytes.data(), bytes.size()) == 0;
          });
      Event({{"type","wake"},{"message",json::parse(result)},{"session",session}});
    } else if (op=="signal" && online_ && identity_) {
      auto request=v.at("message"); const auto type=request.value("type","");
      if (type!="announcements_list"&&type!="recent_connections_presence") return;
      request["user_id"]=login_.substr(0,login_.find('@'));
      const auto bytes=request.dump(); const bool ok=MiniRtcSendSignalMessage(identity_,bytes.data(),bytes.size())==0;
      if (!ok) Event({{"type","requestFailed"},{"request",request.value("request_id","")}});
    } else if (op=="clipboard") {
      if (v.at("session").get<uint64_t>() != session_ || v.at("connection").get<uint64_t>() != connection_) return;
      const auto& text = v.at("text").get_ref<const std::string&>();
      const auto id = remote_.find(':') == std::string::npos ? remote_ : direct_.RemotePeerId();
      const bool ok = connected_ && !view_only_ && !suspended_ && controller_ && !id.empty() &&
          web_clipboard::ValidText(text, kMaxClipboardBytes) &&
          MiniRtcSendReliableDataFrameToPeer(controller_, text.data(), text.size(), kClipboardStream,
                                             id.data(), id.size()) == 0;
      Event({{"type", "clipboardSent"}, {"ok", ok}}, true);
    } else if (op=="browseFiles") {
      if (connected_ && !view_only_ && browser_ && v.at("connection").get<uint64_t>() == connection_)
        browser_->Command(v.at("message").dump());
    } else if (op=="sendFile") {
      const auto path = v.at("path").get<std::string>();
      const auto name = v.at("name").get<std::string>();
      const auto id = v.at("fileId").get<uint32_t>();
      // The sender owns only disposable copies from the application's staging directory.
      const auto parent = std::filesystem::weakly_canonical(std::filesystem::path(path).parent_path());
      const bool staged = parent == std::filesystem::weakly_canonical(directory_ + "/outgoing");
      const bool current = v.at("connection").get<uint64_t>() == connection_;
      if (!current || !connected_ || view_only_ || !staged || !files_ || !id ||
          !files_->Start(path, name, Clock::now(), id)) {
        if (staged) { std::error_code error; std::filesystem::remove(path, error); }
        if (current) Event({{"type","file"},{"fileId",id},{"name",name},{"progress",-1},
                            {"sending",true},{"path",""}}, true);
      }
    } else if (connected_) {
      if (op=="windowsUnlock") {
        if (v.at("connection").get<uint64_t>() != connection_) return;
        const auto& target = v.at("target").get_ref<const std::string&>();
        const auto packet = windows_unlock_.Submit(target, v.at("password").get_ref<const std::string&>(),
                                                   v.value("blank", false));
        if (view_only_ || suspended_ || !controller_ || packet.empty() ||
            MiniRtcSendReliableDataFrame(controller_, packet.data(), packet.size(), kControlStream) != 0)
          Event({{"type", "windowsUnlock"}, {"state", "failed"}, {"target", target}}, true);
      } else if (op=="viewOnly") {
        if (v.at("connection").get<uint64_t>() != connection_) return;
        Release();
        view_only_ = v.at("viewOnly").get<bool>();
        PublishCursor();
        if (view_only_ && browser_) browser_->Pause();
      } else if (op=="microphone") {
        if (v.at("connection").get<uint64_t>() != connection_) return;
        const auto request = v.at("request").get<uint32_t>();
        if (!request) { microphone_.Stop(); return; }
        const auto target = remote_.find(':') == std::string::npos ? remote_ : direct_.RemotePeerId();
        microphone_.Start(controller_, target, request, microphone_windows_,
            [this](uint32_t id, bool sharing, const char* error) {
              Event({{"type", "microphone"}, {"request", id}, {"ok", sharing}, {"text", error}}, true);
            });
      } else if (op=="gameInput") {
        if (v.at("connection").get<uint64_t>() != connection_) return;
        const auto control = static_cast<mobile_controller::GameControl>(v.at("flag").get<int>());
        if (control == mobile_controller::GameControl::reset || !suspended_)
          GameEvent(control, v.at("x").get<float>(), v.at("y").get<float>(), v.at("code").get<int>());
      } else if (op == "touch") {
        if (v.at("connection").get<uint64_t>() != connection_) return;
        RemoteAction frame{};
        const nlohmann::json message = {{"type", touch_frame}, {"display", v.at("displayId")}, {"contacts", v.at("contacts")}};
        if (frame.from_json(message.dump()) && (!suspended_ || frame.contacts.empty())) {
          focus_tap_.Observe(frame, v.value("request", 0u));
          Send(frame, kMouseStream);
        }
      } else if (op=="pointer") {
        const int flag=v.at("flag").get<int>(); const float x=v.at("x").get<float>(),y=v.at("y").get<float>();
        if (flag<0||flag>8||!std::isfinite(x)||!std::isfinite(y)) return;
        cursor_.NoteInput();
        PublishCursor();
        game_pointer_.x=std::clamp(x,0.f,1.f); game_pointer_.y=std::clamp(y,0.f,1.f);
        if (flag>=1&&flag<=6) { unsigned bit=1u<<((flag-1)/2); if (flag&1) buttons_|=bit; else buttons_&=~bit; }
        RemoteAction a{}; a.type=mouse; a.m={game_pointer_.x,game_pointer_.y,std::clamp(v.value("scroll",0),-120,120),static_cast<MouseFlag>(flag)};
        focus_tap_.Observe(a, v.value("request", 0u));
        Send(a,kMouseStream);
      } else if (op == "text") {
        if (suspended_ || v.at("connection").get<uint64_t>() != connection_) return;
        const auto& text = v.at("text").get_ref<const std::string&>();
        if (text.empty() || text.size() > kMaxTextInputBytes || text.find('\0') != std::string::npos) return;
        RemoteAction action{};
        action.type = text_input;
        action.text = text;
        Send(action, kKeyboardStream);
      } else if (op=="key"||op=="virtualKey") {
        const int key=op=="key"?ToVirtualKey(v.at("code").get<int>()):v.at("code").get<int>();
        if (key<=0||key>255) return;
        const bool down = v.at("down").get<bool>();
        auto send = [this](int code, bool pressed) {
          if (pressed) keys_.insert(code); else keys_.erase(code);
          RemoteAction a{}; a.type=keyboard;
          a.k={size_t(code),0,false,pressed?key_down:key_up};
          Send(a,kKeyboardStream);
        };
        if (op == "virtualKey") {
          send(key, down);
        } else {
          for (const auto& edge : keyboard_mapping_.Apply(key, down, v.value("text", ""), v.value("swap", false)))
            send(edge.key.key_value, edge.down);
        }
      } else if (op=="chord") {
        if (v.at("connection").get<uint64_t>() != connection_) return;
        const int key=v.at("code").get<int>();
        const auto modifiers=v.at("modifiers").get<std::vector<int>>();
        if (key<=0||key>255||modifiers.size()>4) return;
        std::vector<int> ordered;
        for (const int modifier : {17,16,18,91})
          if (std::find(modifiers.begin(),modifiers.end(),modifier)!=modifiers.end()) ordered.push_back(modifier);
        const auto stroke=[this](int code,bool down) {
          if (down) keys_.insert(code); else keys_.erase(code);
          RemoteAction a{}; a.type=keyboard; a.k={size_t(code),0,false,down?key_down:key_up}; Send(a,kKeyboardStream);
        };
        for (const int modifier : ordered) stroke(modifier,true);
        stroke(key,true); stroke(key,false);
        for (auto it=ordered.rbegin();it!=ordered.rend();++it) stroke(*it,false);
      } else if (op=="display" || op=="followDisplay") {
        const int index = v.at("index").get<int>();
        if (index >= 32 || index < (op == "followDisplay" ? -1 : 0) ||
            (op == "display" && displays_.Stream(index).empty())) return;
        Release();
        if (op == "followDisplay" || !displays_.Live()) {
          display_ = index;
          renderer_.Clear(++video_generation_);
          first_frame_retry_ = {};
        }
        if (op=="display") {
          RemoteAction a{}; a.type=display_id; a.d=index; Send(a);
        }
      } else if (op=="visible") {
        suspended_=!v.at("visible").get<bool>();
        if (suspended_) {
          renderer_.Clear(++video_generation_);
          first_frame_retry_ = {};
        }
        UpdateAudioPlayback();
      } else if (op=="mute") {
        muted_=v.at("muted").get<bool>();
        UpdateAudioPlayback();
      } else if (op=="videoSettings") {
        const int q=v.at("quality"),fps=v.at("frameRate"),pref=v.at("preference");
        if(q<0||q>2||!crossdesk::IsVideoFrameRate(fps)||pref<0||pref>2)return;
        auto bytes=mobile_controller::VideoSettingsMessage(q,fps,pref,v.at("request").get<uint32_t>());
        if(MiniRtcSendReliableDataFrame(controller_,bytes.data(),bytes.size(),kControlStream)!=0)
          Event({{"type","settingsFailed"},{"request",v.at("request")}},true);
      } else if (op=="disconnectLock") {
        if (v.at("connection").get<uint64_t>() != connection_) return;
        const auto request = v.at("request").get<uint32_t>();
        const auto bytes = mobile_controller::DisconnectLockMessage(request);
        if (bytes.empty() || MiniRtcSendReliableDataFrame(
                controller_, bytes.data(), bytes.size(), kControlStream) != 0)
          Event({{"type", "disconnectLockFailed"}, {"request", request}}, true);
      } else if (op=="displayResolution") {
        if (view_only_ || v.at("connection").get<uint64_t>() != connection_) return;
        const auto request = v.at("request").get<int64_t>();
        if (request <= 0 || request > UINT32_MAX) return;
        auto action = mobile_controller::DisplayResolutionAction(
            v.at("displayId").get<int>(), v.at("displayKey").get<std::string>(),
            v.value("width", 0), v.value("height", 0), uint32_t(request),
            v.value("virtualFollow", false), v.value("viewportScale", 0), v.value("scalePercent", 0));
        if (!SendDisplayAction(controller_, displays_, std::move(action)))
          Event({{"type", "resolutionFailed"}, {"request", request}}, true);
      } else if (op=="privacy") {
        const auto bytes = mobile_controller::PrivacyMessage(
            v.at("flag").get<int>(), v.at("blockLocalInput").get<bool>());
        if (bytes.empty() ||
            MiniRtcSendReliableDataFrame(controller_, bytes.data(), bytes.size(), kControlStream) != 0)
          Event({{"type", "privacyFailed"}, {"request", v.at("request")}}, true);
      } else if (op=="sas") {
        if (view_only_) return;
        const auto bytes=mobile_controller::SecureAttentionMessage();
        const bool ok=MiniRtcSendReliableDataFrame(controller_,bytes.data(),bytes.size(),kControlStream)==0;
        Event({{"type","feedback"},{"text",ok?"已发送 Ctrl+Alt+Del":"指令发送失败，请重试"}},true);
      } else if (op=="preview") {
        std::lock_guard lock(preview_mutex_);
        preview_path_=preview_directory_+"/preview-"+std::to_string(video_generation_)+"-"+std::to_string(++preview_epoch_)+".rgba";
      } else if (op=="cancelPreview") CancelPreview();
    }
  }
  void Tick() {
    const auto now=Clock::now();
    // An established media session can survive a signaling outage in the background.
    if(identity_&&!online_&&!connected_&&!(controller_ && remote_.find(':') != std::string::npos)&&now-signal_started_>std::chrono::seconds(40)) {
      Event({{"type","error"},{"text","服务器连接超时，请检查地址和网络"}}); Stop();
    }
    if(connecting_&&now-connection_started_>std::chrono::seconds(40)) Disconnect("连接超时，请确认设备在线");
    if(!connected_)return;
    microphone_.Tick();
    if (first_frame_retry_.Due(surface_id_ && !suspended_ && rendered_generation_ != video_generation_.load(), now)) {
      const auto id = remote_.find(':') == std::string::npos ? remote_ : direct_.RemotePeerId();
      const auto stream = displays_.Stream(display_.load());
      MiniRtcRequestRemoteVideoKeyFrame(controller_, id.data(), id.size(), stream.c_str());
    }
    if (browser_) browser_->Tick(now);
    if(files_)files_->Pump();
    if(now-keyboard_sent_>=std::chrono::milliseconds(200)) {
      RemoteAction a{}; a.type=keyboard_state; a.ks = {}; a.ks.seq=++keyboard_sequence_;
      auto held = keys_;
      for (const auto& [slot, key] : game_.HeldBindings())
        if (key > 0) held.insert(key);
      for(int key:held) { if(a.ks.pressed_count>=kMaxKeyboardStateKeys)break; a.ks.pressed_keys[a.ks.pressed_count++]={size_t(key),0,false}; }
      Send(a,kKeyboardStream); keyboard_sent_=now;
      const auto local=std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
      const auto rtc=MiniRtcGetSystemTimeMicros(controller_); if(rtc>0)clock_offset_=rtc-local;
    }
  }
  void Run() {
    for(;;) {
      std::function<void()> fn;
      auto deadline = Clock::time_point::max();
      if (connected_) {
        deadline = keyboard_sent_ + std::chrono::milliseconds(200);
        if (microphone_.pending())
          deadline = std::min(deadline, Clock::now() + std::chrono::milliseconds(microphone_.pollDelayMs()));
        if (files_ && files_->Sending()) deadline = std::min(deadline, Clock::now() + std::chrono::milliseconds(10));
      } else {
        if (identity_ && !online_ && !(controller_ && remote_.find(':') != std::string::npos))
          deadline = signal_started_ + std::chrono::seconds(40);
        if (connecting_) deadline = std::min(deadline, connection_started_ + std::chrono::seconds(40));
      }
      { std::unique_lock lock(queue_mutex_);
        auto queued = [this] { return stopping_ || !pending_.empty(); };
        if (deadline == Clock::time_point::max()) ready_.wait(lock, queued);
        else ready_.wait_until(lock, deadline, queued);
        if(stopping_)break; if(!pending_.empty()){fn=std::move(pending_.front());pending_.pop_front();} }
      try { if(fn)fn(); Tick(); }
      catch(const std::exception&) { Event({{"type","error"},{"text","操作失败，请检查连接参数或重新连接"}}); }
    }
    Stop();
  }
  std::mutex queue_mutex_,events_mutex_,preview_mutex_;
  uint64_t preview_epoch_ = 0;
  std::condition_variable ready_;
  std::deque<std::function<void()>> pending_;
  json events_=json::array();
  bool stopping_=false,online_=false,connecting_=false;
  bool view_only_ = false;
  std::atomic<bool> connected_{false},muted_{false},suspended_{false};
  std::atomic<uint64_t> session_{0},connection_{0},video_generation_{1},frame_id_{0};
  std::atomic<int64_t> clock_offset_{0};
  RemoteDisplayCatalog displays_;
  std::atomic<int> display_{0};
  std::atomic<uint64_t> rendered_generation_{0};
  uint64_t surface_id_ = 0;
  std::atomic<uint64_t> surface_epoch_{0};
  FirstFrameRetry first_frame_retry_;
  MiniRtcPeerPtr* identity_=nullptr;
  MiniRtcPeerPtr* controller_=nullptr;
  bool full_proxy_ = false;
  std::unique_ptr<Context> identity_context_,control_context_;
  std::unique_ptr<mobile_controller::FileTransferSession> files_;
  std::unique_ptr<mobile_controller::MobileFileBrowser> browser_;
  mobile_controller::DirectConnection direct_;
  mobile_controller::WindowsUnlock windows_unlock_;
  mobile_controller::MobileWake wake_;
  std::unique_ptr<mobile_controller::DeviceTrustIdentity> trust_;
  std::string server_,proxy_,logs_,login_,controller_login_,remote_,directory_,preview_directory_,preview_path_,version_;
  std::vector<DisplayResolutionPreference> preferred_display_resolutions_;
  int port_=9099,signal_status_=-1;
  uint64_t signal_generation_=0;
  mobile_controller::MobileCursorPresentation cursor_;
  RemoteCursorShape published_shape_ = RemoteCursorShape::default_cursor;
  RemoteCursorPosition published_position_;
  std::shared_ptr<const CapturedCursorImage> published_bitmap_;
  // Poll atomically pairs the coalesced JSON event with its immutable pixels.
  std::shared_ptr<const CapturedCursorImage> queued_bitmap_, polled_bitmap_;
  void PublishCursor() {
    const auto shape = cursor_.Shape();
    const auto bitmap = cursor_.Bitmap(shape);
    // Coalesce moves independently so they never replace an unpolled bitmap.
    const auto position = view_only_ ? HostCursorPositionFor(cursor_.State(), bool(bitmap))
                                     : RemoteCursorPosition{};
    if (!(position == published_position_) &&
        Event({{"type", "cursorPosition"}, {"displayId", position.display_id},
               {"x", position.x}, {"y", position.y}}, true))
      published_position_ = position;
    if (shape == published_shape_ && bitmap == published_bitmap_) return;
    json event = {{"type", "cursor"}, {"shape", static_cast<int>(shape)}};
    if (bitmap) {
      event["width"] = bitmap->width;
      event["height"] = bitmap->height;
      event["hotX"] = bitmap->hotspot_x;
      event["hotY"] = bitmap->hotspot_y;
      event["scale"] = cursor_.DisplayScale(*bitmap);
    }
    if (Event(std::move(event), true, bitmap)) {
      published_shape_ = shape;
      published_bitmap_ = bitmap;
    }
  }
  mobile_controller::GameInput game_;
  mobile_controller::MobileFocusTap focus_tap_;
  mobile_controller::GamePointer game_pointer_;
  mobile_controller::MobileKeyboardMapping keyboard_mapping_;
  std::set<int> keys_;
  unsigned buttons_=0;
  uint32_t keyboard_sequence_=0;
  Clock::time_point signal_started_,connection_started_,keyboard_sent_;
  AudioPlayer audio_;
  mobile_controller::MobileMicrophone<MicrophoneInput> microphone_;
  bool microphone_windows_ = false;
  Renderer renderer_;
  std::thread worker_;
};
std::mutex mobile_mutex;
std::unique_ptr<MobileSession> mobile;
}
void MobileCommand(const std::string& text) {
  if(text.size()>1024*1024)return;
  std::lock_guard lock(mobile_mutex);
  if(!mobile)mobile=std::make_unique<MobileSession>();
  mobile->Command(text);
}
std::string MobilePoll() { std::lock_guard lock(mobile_mutex); return mobile?mobile->Poll():"[]"; }
std::shared_ptr<const std::vector<uint8_t>> MobileCursorPixels() {
  std::lock_guard lock(mobile_mutex);
  return mobile ? mobile->CursorPixels() : nullptr;
}
void MobileShutdown() { std::lock_guard lock(mobile_mutex); mobile.reset(); }
std::string MobileMatchDisplayResolution(const std::string& request) {
  return mobile_controller::MatchDisplayResolution(request);
}
std::string MobileKeyboardMapping(const std::string& request) {
  return mobile_controller::UpdateKeyboardMapping(request, false, [](int key) { return FromVirtualKey(key); });
}
std::string MobileGameLayout(const std::string& request) { return mobile_controller::UpdateGameLayout(request); }
std::string MobileGenerateTrustKey() { return mobile_controller::DeviceTrustIdentity::GeneratePrivateKey(); }
std::optional<std::string> MobileNormalizeProxy(const std::string& input, bool full) {
  char url[MiniRtcSignalingProxyCapacity];
  const auto normalize = full ? MiniRtcNormalizeNetworkProxy : MiniRtcNormalizeSignalingProxy;
  if (normalize(input.data(), input.size(), url, sizeof(url)) != 0) return std::nullopt;
  return std::string(url);
}
std::string MobileDirectEndpoint(const std::string& input, bool domain_only) {
  if (domain_only && !mobile_controller::DirectConnection::IsDomain(input))
    return {};
  return mobile_controller::DirectConnection::Endpoint(input);
}
std::string MobileDiagnosticReport(const std::string& request) {
  try {
    const auto value = json::parse(request);
    char report[2048]{};
    MiniRtcReadDiagnosticReport((value.at("directory").get<std::string>() + "/diagnostics").c_str(),
        value.at("host").get_ref<const std::string&>().c_str(), value.at("port").get<int>(),
        value.at("failure").get<bool>(), report, sizeof(report));
    return report;
  } catch (...) { return {}; }
}

std::string MobileTrustInfo(const std::string& seed, const std::string& device_id) {
  mobile_controller::DeviceTrustIdentity trust(seed);
  return json{{"pairing", trust.PairingInfo(device_id.substr(0, device_id.find('@')), "CrossDesk HarmonyOS Mobile")},
              {"fingerprint", trust.Fingerprint()}}.dump();
}
}
