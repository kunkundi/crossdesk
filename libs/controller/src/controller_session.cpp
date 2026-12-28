#include "controller_session.h"
#include "controller_diagnostics.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <display_stream_id.h>
#include <preview_subscription.h>
#include <stdexcept>
#include <stream_names.h>
#include <system_audio_stream.h>

namespace crossdesk {
using nlohmann::json;
namespace {
constexpr int kLanStatus = 6;

bool AvailableDisplay(const HostDisplay &display) {
  return display.right > display.left && display.bottom > display.top;
}

// Only expose stable error codes. LAN errors can include text from the peer
// or an OS-specific socket message.
const char *LanError(const std::string &reason, bool connected) {
  if (reason == "RemoteClosed") return "remote_disconnected";
  if (connected) return "connection_lost";
  if (reason == "InvalidCredentials") return "incorrect_password";
  if (reason == "AuthenticationRateLimited") return "lan_rate_limited";
  if (reason == "Busy") return "lan_busy";
  if (reason == "HostKeyChanged" || reason == "FingerprintMismatch")
    return "lan_fingerprint_changed";
  if (reason == "FingerprintMissing") return "lan_fingerprint_missing";
  if (reason == "InvalidCertificate") return "lan_invalid_certificate";
  if (reason == "IncompatibleProtocol") return "lan_incompatible_protocol";
  if (reason == "DnsTimeout" || reason == "LocalNameTimeout") return "lan_dns_timeout";
  if (reason == "DnsFailed" || reason == "DnsNoUsableAddress" ||
      reason == "LocalNameFailed") return "lan_dns_failed";
  if (reason == "IceConnectionTimeout") return "lan_ice_timeout";
  if (reason == "UnsupportedNetworkPath") return "lan_unsupported_network_path";
  if (reason == "Timeout") return "connection_timeout";
  if (reason == "DirectPortUnreachable" || reason == "ConnectionFailed" ||
      reason.rfind("ConnectionFailed:", 0) == 0) return "lan_direct_unreachable";
  return "connection_failed";
}
} // namespace

ControllerSession::~ControllerSession() { Disconnect(); }
void ControllerSession::Enqueue(Event e) noexcept {
  try {
    std::lock_guard lock(mutex_);
    if (stopping_)
      return;
    if (events_.size() == 64) {
      overflow_ = true;
      return;
    }
    events_.push_back(std::move(e));
  } catch (...) { /* Allocation failure cannot escape a C callback. */
  }
}
void ControllerSession::Signal(MiniRtcSignalStatus s, const char *id, size_t n,
                               void *p) {
  try {
    static_cast<ControllerSession *>(p)->Enqueue(
        {0, s, id && n < 256 ? std::string(id, n) : ""});
  } catch (...) {
  }
}
void ControllerSession::Connection(MiniRtcConnectionStatus s, const char *, size_t,
                                   void *p) {
  auto &session = *static_cast<ControllerSession *>(p);
  // The LAN manager consumes raw RTC status. Only its authenticated callback
  // can publish a connected session to the controller.
  if (session.direct_.Status(s)) return;
  session.Enqueue({1, s, {}});
}
void ControllerSession::Data(const char *data, size_t n, const char *, size_t,
                             const char *stream, size_t sn, void *p) {
  auto &session = *static_cast<ControllerSession *>(p);
  try {
    if (data && n && n <= 256 * 1024 && stream && sn < 64) {
      const std::string_view source(stream, sn);
      if (source == kFileStream || source == kFileFeedbackStream) {
        session.Enqueue({source == kFileStream ? 4 : 5, 0, std::string(data, n)});
        return;
      }
    }
    if (data && n && n <= web_clipboard::kHeaderBytes + web_clipboard::kChunkBytes &&
        stream && sn == std::strlen(web_clipboard::kStream) &&
        std::string_view(stream, sn) == web_clipboard::kStream) {
      session.Enqueue({3, 0, std::string(data, n)});
      return;
    }
    if (data && n && n <= 65536 && stream && sn < 64 &&
        (std::string(stream, sn) == kControlStream ||
         std::string(stream, sn) == kWebControlStream))
      session.Enqueue({2, 0, std::string(data, n)});
  } catch (...) {
  }
}
bool ControllerSession::AcceptsVideoLocked(const char *stream, size_t size) const {
  return !stopping_ && stream && size && size == video_stream_.size() &&
         std::string_view(stream, size) == video_stream_;
}
void ControllerSession::Video(const MiniRtcVideoFrame *f, const char *, size_t,
                              const char *stream, size_t n, void *p) {
  auto &s = *static_cast<ControllerSession *>(p);
  try {
    std::lock_guard lock(s.mutex_);
    if (f && s.AcceptsVideoLocked(stream, n) &&
        (!f->received_timestamp || f->received_timestamp >= s.capture_since_us_) &&
        s.frames_.Submit(*f, s.generation_) && s.catalog_.AcceptFrame(std::string_view(stream, n)))
      s.last_frame_received_ = std::chrono::steady_clock::now();
  } catch (...) {
  }
}
void ControllerSession::Network(const char *, size_t, MiniRtcTraversalMode mode,
                                const MiniRtcNetTrafficStats *stats,
                                const char *, size_t, void *p) {
  auto &session = *static_cast<ControllerSession *>(p);
  if (stats) {
    std::lock_guard lock(session.mutex_);
    session.network_ = *stats;
    session.traversal_ = mode;
  }
}
MiniRtcParams ControllerSession::Parameters() {
  MiniRtcParams p{};
  std::snprintf(p.signal_server_ip, sizeof(p.signal_server_ip), "%s",
                options_.host.c_str());
  std::snprintf(p.log_path, sizeof(p.log_path), "%s",
                options_.log_directory.c_str());
  p.signal_server_port = options_.port;
  p.hardware_acceleration = options_.hardware_acceleration;
#if !defined(__OHOS__)
  p.native_video_output = true;
#endif
  p.av1_encoding = false;
  p.turn_mode = options_.force_relay ? MiniRtcTurnForceUdpTcp : MiniRtcTurnAutoUdpTcp;
  p.enable_srtp = true;
  p.video_content_type = MiniRtcVideoContentTypeScreenContent;
  p.video_quality = MiniRtcVideoQualityLow;
  p.video_frame_rate = 30;
  p.video_degradation_preference =
      MiniRtcVideoDegradationPreferenceMaintainResolution;
  p.on_signal_status = Signal;
  p.on_connection_status = Connection;
  p.on_net_status_report = Network;
  p.on_receive_data_buffer = Data;
  p.on_receive_video_frame = Video;
  EnableDisplayReception(p);
  p.on_receive_encoded_video = EncodedVideo;
  p.on_receive_audio_buffer = Audio;
  p.user_id = "cli";
  p.user_data = this;
  return p;
}
void ControllerSession::Connect(SessionOptions options, std::string device,
                                std::string password) {
  Start(std::move(options), std::move(device), std::move(password), false, {}, false);
}
void ControllerSession::ConnectLan(SessionOptions options, std::string endpoint,
                                   std::string password, const std::string &expected_key,
                                   bool saved_password) {
  Start(std::move(options), std::move(endpoint), std::move(password), true,
        expected_key, saved_password);
}
void ControllerSession::Start(SessionOptions options, std::string device,
                              std::string password, bool direct,
                              const std::string &expected_key, bool saved_password) {
  Disconnect();
  if (direct) {
    device = direct_.Endpoint(device);
    if (device.empty()) throw std::invalid_argument("INVALID_LAN_ENDPOINT");
    if (!direct_.ValidPassword(password))
      throw std::invalid_argument("INVALID_LAN_PASSWORD");
    if ((!expected_key.empty() || (saved_password && direct_.IsDomain(device))) &&
        !direct_.ValidFingerprint(expected_key))
      throw std::invalid_argument("INVALID_LAN_FINGERPRINT");
  } else if (device.size() != 9 ||
             device.find_first_not_of("0123456789") != std::string::npos)
    throw std::invalid_argument("device ID must contain 9 digits");
  if (password.size() > 256 || password.find('\0') != std::string::npos)
    throw std::invalid_argument("invalid password length or encoding");
  if (options.log_directory.empty() || options.log_directory.size() >= 256 ||
      options.display < 0 || options.display > 63)
    throw std::invalid_argument("invalid log directory or display index");
  options_ = std::move(options);
  device_ = std::move(device);
  password_ = std::move(password);
  direct_mode_ = direct;
  peer_fingerprint_.clear();
  state_ = direct ? "connecting" : "registering";
  error_.clear();
  remote_capabilities_ = json::object();
  remote_results_.clear();
  input_requests_.clear();
  capability_request_ = 0;
  clipboard_ready_ = false;
  clipboard_assembler_ = {};
  catalog_.Reset();
  view_epoch_ = 0;
  displays_.clear();
  fixed_display_.reset();
  capture_epoch_.reset();
  host_platform_ = HostPlatform::Unknown;
  preview_supported_ = resolution_ = high_frame_rate_ = fps15_ = bandwidth_ = text_supported_ =
      false;
  preview_request_ = preview_ack_ = 0;
  preview_accepted_ = false;
  deadline_ = std::chrono::steady_clock::now() + options_.timeout;
  {
    std::lock_guard lock(mutex_);
    stopping_ = false;
    overflow_ = false;
    events_.clear();
    network_ = MiniRtcEmptyNetTrafficStats();
    traversal_ = MiniRtcTraversalUnknown;
    ResetVideoLocked(options_.display);
  }
  // The server assigns a temporary controller identity on this connection.
  // Never register a desktop identity or persist local credentials.
  client_id_.clear();
  if (const char *reason = InitializeControllerDiagnostics(options_.log_directory))
    return Fail(reason);
  if (direct) {
    WriteControllerDiagnostic("LAN direct connecting");
  } else {
    WriteControllerDiagnostic("Session registering");
    MiniRtcSignalServerAddress address{};
    if (options_.host.size() >= sizeof(MiniRtcParams::signal_server_ip) ||
        options_.port < 1 || options_.port > 65535 ||
        MiniRtcParseSignalServerAddress(options_.host.data(), options_.host.size(), &address) != 0)
      return Fail("invalid_signaling_address");
    if (options_.network_proxy.empty() &&
        (!options_.proxy_username.empty() || !options_.proxy_password.empty()))
      return Fail("invalid_network_proxy");
  }

  // Capture the synchronous result before cleanup. Do not log endpoints,
  // proxy credentials or exception text.
  const auto fail_startup = [this](const char *step) {
    const auto error = MiniRtcGetLastStartupError();
    WriteControllerDiagnostic(std::string("Startup failed: step=") + step +
                              " system_error=" + std::to_string(error.system_error));
    switch (error.kind) {
    case MiniRtcStartupInvalidProxy: return Fail("invalid_network_proxy");
    case MiniRtcStartupResourceExhausted: return Fail("resource_exhausted");
    case MiniRtcStartupSignalingFailed: return Fail("signaling_initialization_failed");
    default: return Fail("peer_creation_failed");
    }
  };
  auto p = Parameters();
  if (direct) p.turn_mode = MiniRtcTurnDisabled;
  if (direct || options_.network_proxy.empty()) {
    peer_ = MiniRtcCreatePeer(&p);
  } else {
    MiniRtcNetworkProxy proxy{sizeof(proxy), MiniRtcNetworkProxyVersion, options_.network_proxy.c_str(),
        options_.proxy_username.c_str(), options_.proxy_password.c_str()};
    peer_ = MiniRtcCreatePeerWithNetworkProxy(&p, nullptr, MiniRtcVideoCodecH264, &proxy);
  }
  if (!peer_)
    return fail_startup("create_peer");
  if (!options_.diagnostic_directory.empty())
    MiniRtcSetDiagnosticDirectory(peer_, options_.diagnostic_directory.c_str());
  if (!options_.cache_directory.empty())
    MiniRtcSetIcePathCacheDirectory(peer_, options_.cache_directory.c_str());
  if (system_audio::Register(peer_, kAudioStream) != 0 ||
      MiniRtcAddDataStream(peer_, kDataStream, false) != 0)
    return fail_startup("register_streams");
  for (auto stream : {kMouseStream, kKeyboardStream, kControlStream,
                      web_clipboard::kStream, kFileStream, kFileFeedbackStream})
    if (MiniRtcAddDataStream(peer_, stream, true) != 0)
      return fail_startup("register_streams");
  if (direct) {
    const bool started = direct_.Start(
        peer_, device_, password_, expected_key, saved_password,
        [this](MiniRtcConnectionStatus status, const std::string &fingerprint) {
          Enqueue({kLanStatus, status, fingerprint});
        },
        [this](const std::string &reason) {
          Enqueue({kLanStatus, MiniRtcConnectionFailed, reason});
        });
    std::fill(password_.begin(), password_.end(), '\0');
    password_.clear();
    if (!started) Fail("connection_failed");
    return;
  }
  if (MiniRtcInit(peer_) != 0)
    fail_startup("init_signaling");
}
void ControllerSession::Tick() {
  std::deque<Event> pending;
  bool overflow;
  {
    std::lock_guard lock(mutex_);
    // The host can announce displays before the manager's next tick. Keep
    // those packets in the bounded queue until admission, in arrival order.
    if (direct_mode_ && state_ == "connecting") {
      auto status = std::find_if(events_.begin(), events_.end(),
                                 [](const Event &e) { return e.kind == kLanStatus; });
      if (status != events_.end()) {
        std::rotate(events_.begin(), status, status + 1);
        pending.swap(events_);
      }
    } else {
      pending.swap(events_);
    }
    overflow = overflow_;
  }
  if (Finished() || state_ == "idle")
    return;
  if (overflow) {
    Fail("control_event_overflow");
    return;
  }
  if (!Connected() && std::chrono::steady_clock::now() >= deadline_) {
    Fail(state_ == "registering" ? "signaling_timeout" : "connection_timeout");
    return;
  }
  for (auto &e : pending) {
    if (Finished())
      break;
    if (e.kind == 0) {
      WriteControllerDiagnostic("Signal status: " + std::to_string(e.code));
      if (e.code == MiniRtcSignalTlsCertError) {
        Fail("tls_certificate_error");
        break;
      }
      if (e.code == MiniRtcSignalFailed) {
        Fail("signaling_login_failed");
        break;
      }
      // The initial signaling transport can recover before a remote join is
      // sent. Keep its backoff worker alive within the original deadline.
      const bool server_restart = e.code == MiniRtcSignalServerRestarting;
      if ((e.code == MiniRtcSignalReconnecting || server_restart) && state_ == "registering") {
        WriteControllerDiagnostic("Initial signaling retry within connection deadline");
        continue;
      }
      if (e.code == MiniRtcSignalClosed || e.code == MiniRtcSignalServerClosed ||
          e.code == MiniRtcSignalReconnecting || server_restart) {
        Fail(server_restart ? "server_restarting" : "signaling_disconnected");
        break;
      }
      if (e.code != MiniRtcSignalConnected)
        continue;
      if (state_ == "registering") {
        if (e.data.size() != 13 || e.data.rfind("cli-", 0) != 0 ||
            e.data.find_first_not_of("0123456789", 4) != std::string::npos) {
          Fail("cli_identity_not_supported");
          break;
        }
        client_id_ = e.data;
        state_ = "connecting";
        const auto join = device_ + "@" + password_;
        if (MiniRtcJoinConnection(peer_, join.c_str()) != 0)
          Fail("join_request_failed");
        std::fill(password_.begin(), password_.end(), '\0');
        password_.clear();
      }
    } else if (e.kind == 1 || e.kind == kLanStatus) {
      if (e.kind == kLanStatus) {
        if (e.code != MiniRtcConnectionConnected) {
          Fail(LanError(e.data, Connected()));
          break;
        }
        peer_fingerprint_ = e.data;
      }
      WriteControllerDiagnostic("Connection status: " + std::to_string(e.code) + " (session " + state_ + ")");
      if (e.code == MiniRtcConnectionConnected && !Connected()) {
        state_ = "connected";
        auto hello = MakeHostInformation("CrossDesk CLI", {}, false);
        catalog_.Stamp(hello);
        Send(kControlStream, hello.to_json());
        FreeRemoteAction(hello);
        RemoteAction mute{};
        mute.type = audio_capture;
        mute.a = false;
        Send(kControlStream, mute.to_json());
        capability_request_ = RequestRemote("capabilities");
      } else if (e.code == MiniRtcConnectionIncorrectPassword)
        Fail("incorrect_password");
      else if (e.code == MiniRtcConnectionNoSuchTransmissionId)
        Fail("device_not_found");
      else if (e.code == MiniRtcConnectionRemoteUnavailable)
        Fail("device_offline_or_unavailable");
      else if (e.code == MiniRtcConnectionProxyRelayUnavailable)
        Fail("proxy_relay_unavailable");
      else if (e.code == MiniRtcConnectionFailed)
        Fail(Connected() ? "connection_lost" : "connection_failed");
      else if (e.code == MiniRtcConnectionClosed || e.code == MiniRtcConnectionDisconnected)
        Fail("remote_disconnected");
    } else if ((e.kind == 4 || e.kind == 5) && Connected()) {
      if (files_) files_->Receive(e.data.data(), e.data.size(), e.kind == 5);
    } else if (e.kind == 3 && Connected()) {
      namespace clip = web_clipboard;
      if (e.data.size() < clip::kHeaderBytes) continue;
      const auto kind = clip::Read32(e.data.data());
      const auto id = clip::Read32(e.data.data() + 4);
      if (kind == clip::kReady && !id) { clipboard_ready_ = true; continue; }
      const auto found = remote_results_.find(id);
      if (!id || found == remote_results_.end()) continue;
      if (kind == clip::kApplied || kind == clip::kRejected) {
        found->second = {{"ok", kind == clip::kApplied},
            {"result", {{"applied", kind == clip::kApplied}}}, {"error", "CLIPBOARD_REJECTED"}};
      } else if (kind == clip::kEmpty) {
        found->second = {{"ok", true}, {"result", {{"text", ""}}}};
      } else if (kind == clip::kText) {
        const auto text = clipboard_assembler_.Receive(e.data);
        if (!text.empty()) found->second = {{"ok", true},
            {"result", {{"text", text.substr(clip::kHeaderBytes)}}}};
      }
    } else if (e.kind == 2 && Connected()) {
      auto j = ParseBoundedJson(e.data);
      if (!j.is_object())
        continue;
      if (j.value("type", json{}) == "file_browser") {
        if (files_) files_->Message(std::move(j), host_platform_);
        continue;
      }
      if (j.value("type", json{}) == "automation_result" &&
          j.value("version", json{}) == 1 && j.contains("id") &&
          j["id"].is_number_unsigned()) {
        const auto id = j["id"].get<uint64_t>();
        const auto found = remote_results_.find(id);
        if (found != remote_results_.end()) {
          found->second = j;
          if (id == capability_request_) {
            if (j.value("ok", json{}) == true && j.value("result", json{}).is_object())
              remote_capabilities_ = j["result"];
            if (remote_capabilities_.value("clipboard", json{}) == true)
              Send(web_clipboard::kStream, web_clipboard::Frame(
                  web_clipboard::kHello, 0, web_clipboard::kVersion));
            if (remote_capabilities_.value("files", json{}) == true)
              files_ = std::make_unique<ControllerFiles>([this](const char *stream, const std::string &data) {
                if (!peer_ || !Connected()) return false;
                return MiniRtcSendReliableDataFrame(peer_, data.data(), data.size(), stream) == 0;
              });
            remote_results_.erase(found);
          }
        }
        continue;
      }
      if (j.value("type", json{}) == "deskhub_preview_status") {
        if (j.value("request_id", json{}) == preview_request_ &&
            j.contains("accepted") && j["accepted"].is_boolean()) {
          preview_ack_ = preview_request_;
          preview_accepted_ = j["accepted"];
        }
        continue;
      }
      RemoteAction a{};
      if (!a.from_json(e.data))
        continue;
      if (a.type == host_infomation) {
        host_platform_ = a.i.platform;
        const bool preview_changed = preview_supported_ != a.i.supports_deskhub_preview ||
            resolution_ != a.i.supports_deskhub_resolution || fps15_ != a.i.supports_deskhub_fps15 ||
            high_frame_rate_ != a.i.supports_high_frame_rate || bandwidth_ != a.i.supports_deskhub_bandwidth;
        preview_supported_ = a.i.supports_deskhub_preview;
        resolution_ = a.i.supports_deskhub_resolution;
        fps15_ = a.i.supports_deskhub_fps15;
        high_frame_rate_ = a.i.supports_high_frame_rate;
        bandwidth_ = a.i.supports_deskhub_bandwidth;
        text_supported_ = a.i.supports_text_input;
        if (!UpdateDisplays(a))
          Fail("display_not_available");
        else if (preview_changed)
          Preview();
      }
      FreeRemoteAction(a);
    }
  }
  if (Connected() && options_.fps > 0 && (displays_.empty() || CanSelectDisplay(options_.display))) {
    const auto now = std::chrono::steady_clock::now();
    bool waiting;
    {
      std::lock_guard lock(mutex_);
      // Reuse the bounded first-frame backoff for stalls after a successful
      // decode. Keep paused previews and unavailable outputs idle.
      waiting = last_frame_received_ == std::chrono::steady_clock::time_point{} ||
                now - last_frame_received_ > std::chrono::seconds(2) ||
                (video_output_ && video_wait_key_);
    }
    if (first_frame_retry_.Due(waiting, now)) {
      const auto stream = catalog_.Stream(options_.display);
      const auto remote = direct_mode_ ? direct_.RemotePeerId() : device_;
      if (!remote.empty() && !stream.empty())
        MiniRtcRequestRemoteVideoKeyFrame(peer_, remote.data(), remote.size(), stream.c_str());
    }
  }
  if (files_) files_->Tick();
}
bool ControllerSession::Send(const char *stream, const std::string &payload) {
  return peer_ && Connected() && !payload.empty() &&
         MiniRtcSendReliableDataFrame(peer_, payload.data(), payload.size(), stream) ==
             0;
}
void ControllerSession::ClosePeers() {
  files_.reset();
  {
    std::lock_guard lock(mutex_);
    stopping_ = true;
    audio_enabled_ = false;
    audio_frames_.clear();
    audio_bytes_ = 0;
    ResetVideoLocked(-1);
  }
  if (peer_) {
    if (direct_mode_)
      direct_.Stop();  // Drain callbacks and close the borrowed peer's direct session first.
    else
      MiniRtcLeaveConnection(peer_, device_.c_str());
    MiniRtcDestroyPeer(&peer_);
  }
  std::fill(password_.begin(), password_.end(), '\0');
  password_.clear();
}
void ControllerSession::Fail(const char *reason) {
  WriteControllerDiagnostic("Session failed: " + std::string(reason) + " (stage " + state_ + ")");
  ReleaseInput();
  error_ = reason;
  state_ = "failed";
  control_ = false;
  ClosePeers();
  keys_.clear();
  buttons_.clear();
}
void ControllerSession::Disconnect() {
  if (state_ == "closed" && !control_)
    return;
  ReleaseInput();
  control_ = false;
  ClosePeers();
  keys_.clear();
  buttons_.clear();
  state_ = "closed";
}
bool ControllerSession::UpdateDisplays(const RemoteAction &host) {
  std::vector<HostDisplay> displays;
  if (!catalog_.Update(host)) return true;
  const auto &info = host.i;
  for (size_t i = 0; i < std::min(info.display_num, size_t(64)); ++i)
    displays.push_back({SafeText(info.display_list[i]), info.left[i], info.top[i],
                        info.right[i], info.bottom[i]});
  const size_t selected = options_.display;
  const bool initial = displays_.empty();
  if (host.display_revision) {
    const int target = host.active_display.value_or(-1);
    const bool changed = initial || view_epoch_ != host.view_epoch ||
                         options_.display != target;
    displays_.swap(displays);
    view_epoch_ = host.view_epoch;
    fixed_display_ = host.fixed_display;
    if (!changed) return true;
    keys_.clear();
    buttons_.clear();
    action_keys_.clear();
    action_buttons_.clear();
    if (target < 0) {
      std::lock_guard lock(mutex_);
      ResetVideoLocked(-1);
    } else {
      FollowDisplay(target);
      if (initial && selected != size_t(target) && CanSelectDisplay(int(selected)))
        SelectDisplay(int(selected));
    }
    return true;
  }
  if (displays.empty() || (initial && !host.fixed_display && selected >= displays.size())) return false;
  fixed_display_ = host.fixed_display;
  if (fixed_display_ && size_t(*fixed_display_) >= displays.size()) return false;
  if (host.active_display && size_t(*host.active_display) >= displays.size()) return false;
  const bool new_capture = !initial && host.capture_epoch != capture_epoch_;
  capture_epoch_ = host.capture_epoch;

  // Honor the initial choice for a solo viewer. Subsequent single-capture
  // announcements confirm the host's actual output, including rejected
  // switches. Following an announcement must never echo a selection back.
  const auto follow = fixed_display_ ? fixed_display_ : (initial ? std::nullopt : host.active_display);
  size_t target = follow.value_or(options_.display);
  if (!follow && (target >= displays.size() || !AvailableDisplay(displays[target]))) {
    auto first = std::find_if(displays.begin(), displays.end(), AvailableDisplay);
    target = first == displays.end() ? std::min(selected, displays.size() - 1)
                                     : size_t(first - displays.begin());
  }
  const bool unchanged = !initial && !new_capture && target == selected && selected < displays_.size() &&
      displays_[selected].name == displays[target].name &&
      displays_[selected].left == displays[target].left && displays_[selected].top == displays[target].top &&
      displays_[selected].right == displays[target].right && displays_[selected].bottom == displays[target].bottom;
  displays_.swap(displays);
  // Policy updates must not release input or clear a frame mid-drag.
  if (unchanged) return true;
  if (new_capture || follow || capture_epoch_ == 0 || !AvailableDisplay(displays_[target])) {
    if (new_capture) {
      // The old agent releases its own input. Never replay old releases
      // against the new X server.
      keys_.clear();
      buttons_.clear();
      action_keys_.clear();
      action_buttons_.clear();
    } else {
      ReleaseInput();
    }
    FollowDisplay(static_cast<int>(target));
    return true;
  }
  return SelectDisplay(static_cast<int>(target));
}
void ControllerSession::FollowDisplay(int index) {
  options_.display = index;
  // X11 reuses the same stream across login. A pre-login frame can finish
  // decoding after the new desktop has already submitted its first frame.
  const bool active = capture_epoch_ != 0 && AvailableDisplay(displays_[index]);
  const auto now = active && capture_epoch_ && peer_ ? MiniRtcGetSystemTimeMicros(peer_) : 0;
  std::lock_guard lock(mutex_);
  ResetVideoLocked(active ? index : -1, now > 0 ? now : 0);
}
void ControllerSession::ResetVideoLocked(int display, uint64_t since_us) {
  video_stream_ = catalog_.Stream(display);
  capture_since_us_ = since_us;
  last_frame_received_ = {};
  first_frame_retry_ = {};
  frames_.Reset(++generation_);
  video_sps_.clear();
  video_pps_.clear();
  ClearEncodedVideoLocked();
}
bool ControllerSession::CanSelectDisplay(int index) const {
  return Connected() && capture_epoch_ != 0 && index >= 0 && size_t(index) < displays_.size() &&
         !catalog_.Stream(index).empty() && AvailableDisplay(displays_[index]) && (!fixed_display_ || *fixed_display_ == index);
}
bool ControllerSession::SelectDisplay(int index, bool preserve_input) {
  if (!CanSelectDisplay(index)) return false;
  if (!preserve_input) ReleaseInput();
  RemoteAction a{};
  a.type = display_id;
  a.d = index;
  if (!catalog_.Send(std::move(a), [&](const auto& bytes) { return Send(kControlStream, bytes); }))
    return false;
  if (!catalog_.Live()) FollowDisplay(index);
  return true;
}
void ControllerSession::SetPreview(int fps, int w, int h, int quality,
                                   int bitrate) {
  if (fps < 0 || (fps > 60 && !IsVideoFrameRate(fps)) ||
      w < 2 || h < 2 || (w & 1) || (h & 1) || w > 3840 || h > 2160 ||
      quality < -1 || quality > 2 || bitrate < -1 || bitrate > 100000000)
    throw std::invalid_argument("preview out of range");
  if (fps > 60 && !high_frame_rate_)
    throw std::invalid_argument("VIDEO_SETTINGS_UNSUPPORTED");
  quality = quality < 0 ? options_.quality : quality;
  bitrate = bitrate < 0 ? options_.max_bitrate_bps : bitrate;
  if (options_.fps == fps && options_.preview_width == w &&
      options_.preview_height == h && options_.quality == quality &&
      options_.max_bitrate_bps == bitrate)
    return;
  if (options_.fps == 0 && fps > 0) {
    std::lock_guard lock(mutex_);
    last_frame_received_ = {};
    first_frame_retry_ = {};
  }
  options_.fps = fps;
  options_.preview_width = w;
  options_.preview_height = h;
  options_.quality = quality;
  options_.max_bitrate_bps = bitrate;
  Preview();
}
void ControllerSession::Preview() {
  if (!Connected() || !preview_supported_)
    return;
  PreviewSubscription s;
  s.request_id = ++preview_request_;
  preview_accepted_ = false;
  s.fps = options_.fps == 0              ? 0
          : options_.fps > 15            ? 60
          : options_.fps <= 1            ? 1
          : options_.fps <= 8 || !fps15_ ? 8
                                         : 15;
  // 60 is the existing interactive-mode sentinel, not a 60 FPS request.
  // The encoder cadence is independently specified by frame_rate.
  s.frame_rate = options_.fps <= 30 ? 30 : 60;
  if (options_.fps > 60 && high_frame_rate_) s.frame_rate = options_.fps;
  // Preserve desktop text detail at every cadence, including 30 FPS previews.
  s.preference =
      static_cast<int>(MiniRtcVideoDegradationPreferenceMaintainResolution);
  s.audio = audio_enabled_;
  s.quality = options_.quality;
  if (resolution_) {
    s.version = 2;
    s.width = options_.preview_width;
    s.height = options_.preview_height;
  }
  if (bandwidth_)
    s.max_bitrate_bps = options_.max_bitrate_bps;
  Send(kControlStream, s.ToJson().dump());
}
void ControllerSession::SetControl(bool enabled) {
  if (control_ != enabled)
    WriteControllerDiagnostic(std::string("Remote control: ") + (enabled ? "true" : "false"));
  if (!enabled)
    ReleaseInput();
  control_ = enabled;
}
void ControllerSession::ReleaseInput() {
  // Release buttons before modifiers, so interrupted modified drags do not
  // turn into an unmodified drop. Failed releases remain tracked for cleanup.
  auto buttons = buttons_;
  for (int b : buttons)
    Pointer(pointer_x_, pointer_y_, b + 1);
  auto keys = keys_;
  for (auto it = keys.rbegin(); it != keys.rend(); ++it)
    Key(*it, false);
}
bool ControllerSession::Key(int key, bool down) {
  if ((!control_ && (down || !keys_.count(key))) || !Connected() || key < 0 ||
      key > 255)
    return false;
  RemoteAction a{};
  a.type = keyboard;
  a.k = {size_t(key), 0, false, down ? key_down : key_up};
  if (down)
    keys_.insert(key);
  const bool sent = SendInput(kKeyboardStream, a);
  if (sent && !down)
    keys_.erase(key);
  return sent;
}
void ControllerSession::ReleaseActionInput() {
  const auto buttons = buttons_, keys = keys_;
  for (int button : buttons)
    if (!action_buttons_.count(button)) Pointer(pointer_x_, pointer_y_, button + 1);
  for (auto it = keys.rbegin(); it != keys.rend(); ++it)
    if (!action_keys_.count(*it)) Key(*it, false);
}
bool ControllerSession::Pointer(float x, float y, int flag, int wheel) {
  const bool releasing =
      flag >= 2 && flag <= 6 && !(flag & 1) && buttons_.count(flag - 1);
  if ((!control_ && !releasing) || !Connected() || !std::isfinite(x) ||
      !std::isfinite(y) || x < 0 || y < 0 || x > 1 || y > 1 || flag < 0 || flag > 8 ||
      !ValidWheelSteps(wheel))
    return false;
  RemoteAction a{};
  a.type = mouse;
  a.m = {x, y, wheel, static_cast<MouseFlag>(flag)};
  pointer_x_ = x;
  pointer_y_ = y;
  if (flag >= 1 && flag <= 6 && (flag & 1))
    buttons_.insert(flag);
  const bool sent = SendInput(kMouseStream, a);
  if (sent && flag >= 2 && flag <= 6 && !(flag & 1))
    buttons_.erase(flag - 1);
  return sent;
}
bool ControllerSession::Text(const std::string &text) {
  if (!control_ || !Connected() || !text_supported_ || text.empty() ||
      text.size() > kMaxTextInputBytes)
    return false;
  RemoteAction a{};
  a.type = text_input;
  a.text = text;
  try {
    return SendInput(kKeyboardStream, a);
  } catch (...) {
    return false;
  }
}
std::optional<DecodedFrame> ControllerSession::TakeFrame(DecodedFrame *recycle) {
  return frames_.Take(recycle);
}
json ControllerSession::Status() const {
  json ds = json::array();
  for (size_t i = 0; i < displays_.size(); ++i) {
    if (!AvailableDisplay(displays_[i]) || catalog_.Stream(int(i)).empty()) continue;
    ds.push_back({{"index", i}, {"name", displays_[i].name},
                  {"left", displays_[i].left}, {"top", displays_[i].top},
                  {"right", displays_[i].right}, {"bottom", displays_[i].bottom}});
  }
  std::lock_guard lock(mutex_);
  return {{"state", state_},
          {"transport", direct_mode_ ? "lan" : "id"},
          {"endpoint", direct_mode_ ? device_ : std::string{}},
          {"peer_fingerprint", peer_fingerprint_},
          {"client_id", client_id_},
          {"error", error_},
          {"generation", generation_},
          {"control", control_},
          {"held_key_codes", keys_},
          {"held_mouse_flags", buttons_},
          {"displays", ds},
          {"fixed_display", fixed_display_ ? json(*fixed_display_) : json(nullptr)},
          {"capture_epoch", capture_epoch_ ? json(*capture_epoch_) : json(nullptr)},
          {"platform", HostPlatformName(host_platform_)},
          {"display", options_.display},
          {"text_input", text_supported_},
          {"audio", {{"enabled", audio_enabled_}, {"sample_rate", system_audio::kSampleRate},
                     {"channels", system_audio::kChannels},
                     {"format", "s16le"}, {"received", audio_sequence_}, {"dropped", audio_dropped_}}},
          {"capabilities", remote_capabilities_},
          {"clipboard_ready", clipboard_ready_},
          {"preview_supported", preview_supported_},
          {"preview_resolution_supported", resolution_},
          {"preview_bitrate_supported", bandwidth_},
          {"preview_fps15_supported", fps15_},
          {"high_frame_rate_supported", high_frame_rate_},
          {"preview_request", preview_request_},
          {"preview_ack", preview_ack_},
          {"preview_accepted", preview_accepted_},
          {"preview_width", options_.preview_width},
          {"preview_fps", options_.fps},
          {"preview_height", options_.preview_height},
          {"preview_quality", options_.quality},
          {"preview_bitrate_bps", options_.max_bitrate_bps},
          {"native_video_decoder", SafeText(std::string(
              network_.video_decoder,
              std::find(network_.video_decoder,
                        network_.video_decoder + sizeof(network_.video_decoder), '\0')))},
          {"frames", frames_.Stats()},
          {"video_output",
           {{"enabled", video_output_},
            {"received", video_sequence_},
            {"queued", video_frames_.size()},
            {"queued_bytes", video_bytes_},
            {"waiting_keyframe", video_wait_key_},
            {"has_sps", !video_sps_.empty()},
            {"has_pps", !video_pps_.empty()}}},
          {"network",
           {{"video_bps", network_.video_inbound_stats.bitrate},
            {"rtt_ms", network_.rtt_ms},
            {"srtp", network_.srtp_active},
            {"traversal", int(traversal_)},
            {"relay_protocol", network_.relay_protocol}}}};
}
} // namespace crossdesk
