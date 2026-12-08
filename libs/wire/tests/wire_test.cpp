#include <cstring>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>

#include <display_stream_id.h>
#include <file_transfer_format.h>
#include <remote_action.h>
#include <stream_names.h>

namespace {

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << message << '\n';
  return false;
}

}  // namespace

int main() {
  bool ok = true;

  ok &= Expect(static_cast<int>(crossdesk::ControlType::invalid) == -1 &&
                   static_cast<int>(crossdesk::ControlType::mouse) == 0 &&
                   static_cast<int>(crossdesk::ControlType::keyboard) == 1 &&
                   static_cast<int>(crossdesk::ControlType::audio_capture) == 2 &&
                   static_cast<int>(crossdesk::ControlType::host_infomation) == 3 &&
                   static_cast<int>(crossdesk::ControlType::display_id) == 4 &&
                   static_cast<int>(crossdesk::ControlType::service_status) == 5 &&
                   static_cast<int>(crossdesk::ControlType::service_command) == 6 &&
                   static_cast<int>(crossdesk::ControlType::keyboard_state) == 7 &&
                   static_cast<int>(crossdesk::ControlType::cursor_state) == 8 &&
                   static_cast<int>(crossdesk::ControlType::privacy_command) == 9 &&
                   static_cast<int>(crossdesk::ControlType::privacy_status) == 10 &&
                   static_cast<int>(crossdesk::ControlType::cursor_image) == 20,
               "ControlType wire values changed");
  ok &= Expect(static_cast<int>(crossdesk::RemoteCursorShape::default_cursor) ==
                       0 &&
                   static_cast<int>(crossdesk::RemoteCursorShape::pointer) == 3 &&
                   static_cast<int>(crossdesk::RemoteCursorShape::nwse_resize) ==
                       28,
               "remote cursor wire values changed");
  ok &= Expect(sizeof(crossdesk::FileChunkHeader) == 31 &&
                   sizeof(crossdesk::FileTransferAck) == 28,
               "file transfer wire structure size changed");

  crossdesk::RemoteAction unset_action{};
  ok &= Expect(unset_action.type == crossdesk::ControlType::invalid,
               "default RemoteAction should be invalid");
  ok &= Expect(unset_action.to_json().empty(),
               "invalid RemoteAction should not be serialized");

  crossdesk::RemoteAction parsed_invalid{};
  ok &= Expect(!parsed_invalid.from_json("{\"type\":-1}"),
               "invalid RemoteAction JSON should be rejected");

  crossdesk::RemoteAction unknown_action{};
  unknown_action.type = static_cast<crossdesk::ControlType>(999);
  ok &= Expect(unknown_action.to_json().empty(),
               "unknown RemoteAction type should not be serialized");

  crossdesk::RemoteAction video_codec{};
  video_codec.type = crossdesk::ControlType::video_codec_status;
  std::strcpy(video_codec.vcs.encoder, "H264");
  video_codec.vcs.encode_fps = 48;
  video_codec.vcs.encode_queue_p95_ms = 27;
  video_codec.vcs.encode_queue_drop_percent = 2;
  video_codec.vcs.pacer_rejection_percent = 1;
  std::strcpy(video_codec.vcs.encode_stream, "Display2");
  video_codec.vcs.encode_width = 2560;
  video_codec.vcs.encode_height = 1440;
  video_codec.vcs.resolution_network_blocked = false;
  video_codec.vcs.resolution_frozen = true;
  const auto video_codec_json = video_codec.to_json();
  crossdesk::RemoteAction parsed_video_codec{};
  ok &= Expect(parsed_video_codec.from_json(video_codec_json) &&
                   parsed_video_codec.vcs.encode_fps == 48 &&
                   parsed_video_codec.vcs.encode_queue_p95_ms == 27 &&
                   parsed_video_codec.vcs.encode_queue_drop_percent == 2 &&
                   parsed_video_codec.vcs.pacer_rejection_percent == 1 &&
                   std::string(parsed_video_codec.vcs.encode_stream) ==
                       "Display2" &&
                   parsed_video_codec.vcs.encode_width == 2560 &&
                   parsed_video_codec.vcs.encode_height == 1440 &&
                   !parsed_video_codec.vcs.resolution_network_blocked &&
                   parsed_video_codec.vcs.resolution_frozen,
               "video codec health fields should round-trip");
  crossdesk::RemoteAction legacy_video_codec{};
  ok &= Expect(legacy_video_codec.from_json(
                   R"({"type":14,"video_codec":{"encoder":"H264"}})") &&
                   legacy_video_codec.vcs.encode_fps == -1 &&
                   legacy_video_codec.vcs.encode_queue_p95_ms == -1 &&
                   legacy_video_codec.vcs.encode_queue_drop_percent == -1 &&
                   legacy_video_codec.vcs.pacer_rejection_percent == -1 &&
                   legacy_video_codec.vcs.encode_stream[0] == '\0' &&
                   legacy_video_codec.vcs.encode_width == 0 &&
                   legacy_video_codec.vcs.encode_height == 0 &&
                   !legacy_video_codec.vcs.resolution_network_blocked &&
                   !legacy_video_codec.vcs.resolution_frozen,
               "legacy video codec status should leave health unavailable");
  crossdesk::RemoteAction invalid_video_codec{};
  ok &= Expect(!invalid_video_codec.from_json(
                   R"({"type":14,"video_codec":{"encoder":"H264","encode_fps":48,"encode_queue_p95_ms":27,"encode_queue_drop_percent":101,"pacer_rejection_percent":1}})"),
               "out-of-range video codec health should be rejected");
  crossdesk::RemoteAction partial_dimensions{};
  ok &= Expect(!partial_dimensions.from_json(
                   R"({"type":14,"video_codec":{"encoder":"H264","encode_stream":"Display1","encode_width":1920,"encode_height":1080}})"),
               "partial output-size diagnostics should be rejected");
  crossdesk::RemoteAction invalid_dimensions{};
  ok &= Expect(!invalid_dimensions.from_json(
                   R"({"type":14,"video_codec":{"encoder":"H264","encode_stream":"Display1","encode_width":1920,"encode_height":1080,"resolution_network_blocked":"yes","resolution_frozen":false}})"),
               "invalid adaptation-state type should be rejected");
  crossdesk::RemoteAction impossible_adaptation{};
  ok &= Expect(!impossible_adaptation.from_json(
                   R"({"type":14,"video_codec":{"encoder":"H264","encode_width":0,"encode_height":0,"encode_stream":"","resolution_network_blocked":true,"resolution_frozen":false}})"),
               "adaptation flags without an encoded output should be rejected");
  crossdesk::RemoteAction tiny_dimensions{};
  ok &= Expect(!tiny_dimensions.from_json(
                   R"({"type":14,"video_codec":{"encoder":"H264","encode_stream":"Display1","encode_width":1,"encode_height":1,"resolution_network_blocked":false,"resolution_frozen":false}})"),
               "subsample-sized encoded dimensions should be rejected");
  crossdesk::RemoteAction partial_video_codec{};
  ok &= Expect(!partial_video_codec.from_json(
                   R"({"type":14,"video_codec":{"encoder":"H264","encode_fps":48}})"),
               "partial video codec health should be rejected");
  crossdesk::RemoteAction invalid_outgoing_video_codec{};
  invalid_outgoing_video_codec.type = crossdesk::ControlType::video_codec_status;
  std::strcpy(invalid_outgoing_video_codec.vcs.encoder, "H264");
  invalid_outgoing_video_codec.vcs.encode_fps = 300;
  invalid_outgoing_video_codec.vcs.encode_queue_p95_ms = 10;
  invalid_outgoing_video_codec.vcs.encode_queue_drop_percent = 0;
  invalid_outgoing_video_codec.vcs.pacer_rejection_percent = 0;
  const auto invalid_outgoing_json = invalid_outgoing_video_codec.to_json();
  ok &= Expect(!invalid_outgoing_json.empty() &&
                   invalid_outgoing_json.find("\"encoder\":\"H264\"") !=
                       std::string::npos &&
                   invalid_outgoing_json.find("encode_fps") ==
                       std::string::npos,
               "invalid health metrics should not suppress encoder status");
  crossdesk::RemoteAction invalid_outgoing_dimensions{};
  invalid_outgoing_dimensions.type = crossdesk::ControlType::video_codec_status;
  std::strcpy(invalid_outgoing_dimensions.vcs.encoder, "H264");
  std::strcpy(invalid_outgoing_dimensions.vcs.encode_stream, "Display1");
  invalid_outgoing_dimensions.vcs.encode_width = 1;
  invalid_outgoing_dimensions.vcs.encode_height = 1080;
  ok &= Expect(invalid_outgoing_dimensions.to_json().empty(),
               "invalid outgoing encoded dimensions should be rejected");

  crossdesk::RemoteAction mouse{};
  mouse.type = crossdesk::ControlType::mouse;
  mouse.m = {0.25f, 0.75f, -1, crossdesk::MouseFlag::wheel_vertical};
  crossdesk::RemoteAction parsed_mouse{};
  ok &= Expect(parsed_mouse.from_json(mouse.to_json()),
               "mouse JSON should decode");
  ok &= Expect(parsed_mouse.type == crossdesk::ControlType::mouse &&
                   parsed_mouse.m.x == mouse.m.x &&
                   parsed_mouse.m.y == mouse.m.y &&
                   parsed_mouse.m.s == mouse.m.s &&
                   parsed_mouse.m.flag == mouse.m.flag,
               "mouse JSON round trip changed fields");

  crossdesk::RemoteAction cursor{};
  cursor.type = crossdesk::ControlType::cursor_state;
  cursor.cs = {42, true, crossdesk::RemoteCursorShape::pointer,
               true, 0.25f, 0.75f, 0.001f, -0.002f, 1, true,
               crossdesk::CursorRenderMode::separate,
               crossdesk::CursorHiddenReason::unspecified, UINT64_MAX};
  crossdesk::RemoteAction parsed_cursor{};
  ok &= Expect(parsed_cursor.from_json(cursor.to_json()) &&
                   parsed_cursor.type == crossdesk::ControlType::cursor_state &&
                   parsed_cursor.cs.seq == cursor.cs.seq &&
                   parsed_cursor.cs.visible == cursor.cs.visible &&
                   parsed_cursor.cs.shape == cursor.cs.shape &&
                   parsed_cursor.cs.position_valid &&
                   parsed_cursor.cs.x == cursor.cs.x &&
                   parsed_cursor.cs.y == cursor.cs.y &&
                   parsed_cursor.cs.visual_offset_x ==
                       cursor.cs.visual_offset_x &&
                   parsed_cursor.cs.visual_offset_y ==
                       cursor.cs.visual_offset_y &&
                   parsed_cursor.cs.display_id == cursor.cs.display_id &&
                   parsed_cursor.cs.position_update &&
                   parsed_cursor.cs.image_id == UINT64_MAX,
               "cursor state JSON round trip changed position fields");

  crossdesk::RemoteAction legacy_cursor{};
  ok &= Expect(legacy_cursor.from_json(
                   "{\"type\":8,\"cursor_state\":{\"seq\":1,"
                   "\"visible\":true,\"shape\":0}}") &&
                   !legacy_cursor.cs.position_valid &&
                   legacy_cursor.cs.position_update &&
                   legacy_cursor.cs.display_id == -1 &&
                   legacy_cursor.cs.image_id == 0,
               "legacy cursor state JSON should remain compatible");

  crossdesk::RemoteAction shape_only_cursor{};
  shape_only_cursor.type = crossdesk::ControlType::cursor_state;
  shape_only_cursor.cs = cursor.cs;
  shape_only_cursor.cs.position_update = false;
  crossdesk::RemoteAction parsed_shape_only_cursor{};
  ok &= Expect(parsed_shape_only_cursor.from_json(
                   shape_only_cursor.to_json()) &&
                   !parsed_shape_only_cursor.cs.position_update &&
                   parsed_shape_only_cursor.cs.shape == cursor.cs.shape,
               "shape-only cursor state should preserve update semantics");

  crossdesk::RemoteAction image{};
  image.type = crossdesk::ControlType::cursor_image;
  image.cursor_bitmap = {UINT64_MAX, 32, 24, 6, 24, 1.5f, "aGVsbG8="};
  crossdesk::RemoteAction parsed_image{};
  ok &= Expect(parsed_image.from_json(image.to_json()) &&
                   parsed_image.type == crossdesk::ControlType::cursor_image &&
                   parsed_image.cursor_bitmap.image_id == UINT64_MAX &&
                   parsed_image.cursor_bitmap.width == 32 &&
                   parsed_image.cursor_bitmap.height == 24 &&
                   parsed_image.cursor_bitmap.hotspot_x == 6 &&
                   parsed_image.cursor_bitmap.hotspot_y == 24 &&
                   parsed_image.cursor_bitmap.scale_factor == 1.5f &&
                   parsed_image.cursor_bitmap.data == "aGVsbG8=",
               "cursor image wire metadata changed during round trip");
  ok &= Expect(parsed_image.from_json(
                   R"({"type":20,"image_id":18446744073709551615,"width":32,"height":24,"hotspot_x":-1,"hotspot_y":25,"encoding":"png","data":"AAAA"})") &&
                   parsed_image.cursor_bitmap.image_id == UINT64_MAX &&
                   parsed_image.cursor_bitmap.hotspot_x == 0 &&
                   parsed_image.cursor_bitmap.hotspot_y == 24 &&
                   parsed_image.cursor_bitmap.scale_factor == 1.0f,
               "cursor image numeric ID, optional scale or hotspot bounds changed");
  ok &= Expect(!parsed_image.from_json(
                   R"({"type":20,"image_id":"18446744073709551616","width":32,"height":24,"hotspot_x":0,"hotspot_y":0,"encoding":"png","data":"AAAA"})") &&
                   !parsed_image.from_json(
                   R"({"type":20,"image_id":"0","width":32,"height":24,"hotspot_x":0,"hotspot_y":0,"encoding":"png","data":"AAAA"})") &&
                   !parsed_image.from_json(
                   R"({"type":20,"image_id":"1","width":257,"height":24,"hotspot_x":0,"hotspot_y":0,"encoding":"png","data":"AAAA"})") &&
                   !parsed_image.from_json(
                   R"({"type":20,"image_id":"1","width":32,"height":24,"hotspot_x":0,"hotspot_y":0,"encoding":"gif","data":"AAAA"})"),
               "invalid cursor image metadata must be rejected");
  image.cursor_bitmap.data.assign(crossdesk::kMaxCursorImageBase64 + 1, 'A');
  ok &= Expect(image.to_json().empty(), "oversize cursor image must not be sent");
  const auto oversized_image =
      std::string(R"({"type":20,"image_id":"1","width":32,"height":24,"hotspot_x":0,"hotspot_y":0,"encoding":"png","data":")") +
      image.cursor_bitmap.data + R"("})";
  ok &= Expect(!parsed_image.from_json(oversized_image),
               "oversize cursor image must not be accepted");

  crossdesk::RemoteAction command{};
  command.type = crossdesk::ControlType::service_command;
  command.c.flag = crossdesk::ServiceCommandFlag::send_sas;
  crossdesk::RemoteAction parsed_command{};
  ok &= Expect(parsed_command.from_json(command.to_json()) &&
                   parsed_command.type ==
                       crossdesk::ControlType::service_command &&
                   parsed_command.c.flag ==
                       crossdesk::ServiceCommandFlag::send_sas,
               "service command JSON round trip failed");

  char display_name[] = "Built-in Display";
  char* display_names[] = {display_name};
  int left[] = {0};
  int top[] = {0};
  int right[] = {2560};
  int bottom[] = {1600};
  crossdesk::RemoteAction host{};
  host.type = crossdesk::ControlType::host_infomation;
  std::strcpy(host.i.host_name, "Test Mac");
  std::strcpy(host.i.app_version, "1.5.3-2-20260928");
  host.i.platform = crossdesk::HostPlatform::MacOS;
  host.i.host_name_size = std::strlen(host.i.host_name);
  host.i.display_list = display_names;
  host.i.display_num = 1;
  host.i.left = left;
  host.i.top = top;
  host.i.right = right;
  host.i.bottom = bottom;
  crossdesk::RemoteAction parsed_host{};
  ok &= Expect(parsed_host.from_json(host.to_json()) &&
                   parsed_host.i.display_num == 1 &&
                   std::string(parsed_host.i.host_name) == "Test Mac" &&
                   std::string(parsed_host.i.app_version) == "1.5.3-2-20260928" &&
                   parsed_host.i.platform == crossdesk::HostPlatform::MacOS &&
                   std::string(parsed_host.i.display_list[0]) ==
                       "Built-in Display" &&
                   parsed_host.i.right[0] == 2560 &&
                   parsed_host.i.bottom[0] == 1600,
               "host information JSON round trip failed");
  crossdesk::FreeRemoteAction(parsed_host);

  auto advertised = crossdesk::MakeHostInformation("Host", {}, true,
                                                   "1.5.3-20260928");
  advertised.i.supports_cursor_image = true;
  advertised.i.supports_separate_display_cursor = true;
  advertised.i.uses_wayland_pointer = true;
  ok &= Expect(parsed_host.from_json(advertised.to_json()) &&
                   std::string(parsed_host.i.app_version) == "1.5.3-20260928" &&
                   parsed_host.i.supports_cursor_image && parsed_host.i.supports_separate_display_cursor &&
                   parsed_host.i.uses_wayland_pointer,
               "host information should advertise both cursor images and the Wayland pointer");
  crossdesk::FreeRemoteAction(parsed_host);
  crossdesk::FreeRemoteAction(advertised);

  // The platform is optional metadata, not a requirement for connecting.
  for (const auto& platform : std::vector<std::string>{
           "windows", "linux", "macos", "ios", "android", "harmonyos", "unknown"}) {
    advertised = crossdesk::MakeHostInformation(
        "Host", {}, true, "1.5.3-20260928",
        crossdesk::ParseHostPlatform(platform));
    const auto message = advertised.to_json();
    ok &= Expect(message.find("\"platform\":\"" + platform + "\"") !=
                     std::string::npos,
                 "host factory must advertise the canonical platform string");
    ok &= Expect(parsed_host.from_json(message) &&
                     crossdesk::HostPlatformName(parsed_host.i.platform) == platform,
                 "host platform must survive a JSON round trip");
    crossdesk::FreeRemoteAction(parsed_host);
    crossdesk::FreeRemoteAction(advertised);
  }

  for (const auto& platform_field : std::vector<std::string>{
           "", ",\"platform\":null", ",\"platform\":123", ",\"platform\":true",
           ",\"platform\":[]", ",\"platform\":{}", ",\"platform\":\"\"",
           ",\"platform\":\"future-os\"", ",\"platform\":\"windows\\u0000extra\"",
           ",\"platform\":\"" + std::string(256, 'x') + "\""}) {
    const auto message =
        "{\"type\":3,\"host_info\":{\"host_name\":\"Legacy\","
        "\"display_num\":1,\"displays\":[{\"name\":\"Screen\",\"left\":0,"
        "\"top\":0,\"right\":1920,\"bottom\":1080}]" + platform_field + "}}";
    parsed_host.i.platform = crossdesk::HostPlatform::Windows;
    ok &= Expect(parsed_host.from_json(message) &&
                     parsed_host.i.platform == crossdesk::HostPlatform::Unknown &&
                     !parsed_host.i.supports_cursor_image && !parsed_host.i.supports_separate_display_cursor &&
                     !parsed_host.i.uses_wayland_pointer &&
                     std::string(parsed_host.i.host_name) == "Legacy" &&
                     parsed_host.i.display_num == 1 &&
                     parsed_host.i.right[0] == 1920 && parsed_host.i.bottom[0] == 1080,
                 "missing or invalid platform must be unknown without losing host info");
    crossdesk::FreeRemoteAction(parsed_host);
  }
  advertised = crossdesk::MakeHostInformation("Legacy", {}, false);
  crossdesk::RemoteAction subscription{}, decoded_subscription{};
  subscription.type = crossdesk::ControlType::display_windows;
  subscription.window_displays = {1};
  for (bool separate : {true, false}) {
    subscription.separate_display_cursor = separate;
    ok &= Expect(decoded_subscription.from_json(subscription.to_json()) &&
                     decoded_subscription.window_displays == subscription.window_displays &&
                     decoded_subscription.separate_display_cursor == separate,
                 "display subscription must preserve separate and legacy cursor modes");
  }
  ok &= Expect(advertised.i.platform == crossdesk::HostPlatform::Unknown &&
                   advertised.to_json().find("\"platform\":\"unknown\"") !=
                       std::string::npos,
               "unspecified platform must be advertised as unknown");
  crossdesk::FreeRemoteAction(advertised);

  // Missing and malformed optional versions must not break legacy host info.
  for (const auto& version_field : std::vector<std::string>{
           "", ",\"app_version\":null", ",\"app_version\":123",
           ",\"app_version\":\"\"",
           ",\"app_version\":\"1.5.3\\u0000unexpected\"",
           ",\"app_version\":\"" + std::string(64, '1') + "\""}) {
    const auto message =
        "{\"type\":3,\"host_info\":{\"host_name\":\"Legacy\","
        "\"display_num\":0,\"displays\":[]" + version_field + "}}";
    ok &= Expect(parsed_host.from_json(message) &&
                     parsed_host.i.app_version[0] == '\0',
                 "unknown optional app version should remain empty");
    crossdesk::FreeRemoteAction(parsed_host);
  }
  advertised = crossdesk::MakeHostInformation("Host", {}, false,
                                              std::string(64, '1'));
  ok &= Expect(advertised.i.app_version[0] == '\0',
               "oversized app version must not be truncated");
  crossdesk::FreeRemoteAction(advertised);

  const std::string name = "example.txt";
  const std::string payload = "CrossDesk wire";
  const auto encoded = crossdesk::EncodeFileChunk(
      17, 0, payload.size(), payload.data(),
      static_cast<uint32_t>(payload.size()), &name, true, true);
  crossdesk::FileChunkView chunk;
  ok &= Expect(crossdesk::DecodeFileChunk(
                   encoded.data(), encoded.size(), &chunk),
               "file chunk should decode");
  ok &= Expect(chunk.header.file_id == 17 && chunk.file_name == name &&
                   chunk.payload_size == payload.size() &&
                   std::memcmp(chunk.payload, payload.data(), payload.size()) ==
                       0,
               "file chunk round trip changed fields");
  ok &= Expect(!crossdesk::DecodeFileChunk(
                   encoded.data(), encoded.size() - 1, &chunk),
               "truncated file chunk should be rejected");
  ok &= Expect(crossdesk::EncodeFileChunk(
                   17, payload.size() + 1, payload.size(), nullptr, 0, nullptr,
                   false, false)
                   .empty(),
               "file chunk offset beyond total size should be rejected");
  ok &= Expect(crossdesk::EncodeFileChunk(
                   17, payload.size(), payload.size(), payload.data(), 1,
                   nullptr, false, false)
                   .empty(),
               "file chunk payload beyond remaining size should be rejected");
  ok &= Expect(crossdesk::EncodeFileChunk(
                   17, 0, 1, nullptr, 1, nullptr, false, false)
                   .empty(),
               "non-empty file chunk with null payload should be rejected");
  const std::string oversized_name(
      static_cast<std::size_t>(std::numeric_limits<uint16_t>::max()) + 1,
      'x');
  ok &= Expect(crossdesk::EncodeFileChunk(
                   17, 0, 0, nullptr, 0, &oversized_name, true, true)
                   .empty(),
               "oversized file name should be rejected");

  crossdesk::FileTransferAck ack{};
  ack.magic = crossdesk::kFileAckMagic;
  ack.file_id = 17;
  ack.acked_offset = payload.size();
  ack.total_size = payload.size();
  ack.flags = 1;
  const auto encoded_ack = crossdesk::EncodeFileTransferAck(ack);
  crossdesk::FileTransferAck decoded_ack{};
  ok &= Expect(crossdesk::DecodeFileTransferAck(
                   encoded_ack.data(), encoded_ack.size(), &decoded_ack) &&
                   decoded_ack.file_id == ack.file_id &&
                   decoded_ack.acked_offset == ack.acked_offset &&
                   decoded_ack.flags == ack.flags,
               "file acknowledgement round trip failed");
  ok &= Expect(!crossdesk::DecodeFileTransferAck(
                   encoded_ack.data(), encoded_ack.size() - 1, &decoded_ack),
               "short file acknowledgement should be rejected");
  auto invalid_ack = encoded_ack;
  crossdesk::FileTransferAck invalid_ack_value = ack;
  invalid_ack_value.acked_offset = invalid_ack_value.total_size + 1;
  invalid_ack =
      crossdesk::EncodeFileTransferAck(invalid_ack_value);
  ok &= Expect(!crossdesk::DecodeFileTransferAck(
                   invalid_ack.data(), invalid_ack.size(), &decoded_ack),
               "file acknowledgement beyond total size should be rejected");

  ok &= Expect(std::string(crossdesk::kControlStream) ==
                       "control_data" &&
                   std::string(crossdesk::kFileFeedbackStream) ==
                       "file_feedback",
               "stream names changed");
  ok &= Expect(crossdesk::MakeDisplayStreamId(0) == "Display1" &&
                   crossdesk::MakeDisplayStreamId(2) == "Display3" &&
                   crossdesk::IsRegisteredDisplayStreamId("Display2", 2) &&
                   !crossdesk::IsRegisteredDisplayStreamId("Display3", 2),
               "display stream identifiers changed");
  ok &= Expect(crossdesk::ResolveDisplayStreamId(nullptr, 1) == "Display1" &&
                   crossdesk::ResolveDisplayStreamId("invalid", 3, 1) ==
                       "Display2",
               "display stream fallback changed");
  return ok ? 0 : 1;
}
