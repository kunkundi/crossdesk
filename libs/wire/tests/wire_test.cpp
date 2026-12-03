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
                   static_cast<int>(crossdesk::ControlType::privacy_status) == 10,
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
               true, 0.25f, 0.75f, 0.001f, -0.002f, 1, true};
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
                   parsed_cursor.cs.position_update,
               "cursor state JSON round trip changed position fields");

  crossdesk::RemoteAction legacy_cursor{};
  ok &= Expect(legacy_cursor.from_json(
                   "{\"type\":8,\"cursor_state\":{\"seq\":1,"
                   "\"visible\":true,\"shape\":0}}") &&
                   !legacy_cursor.cs.position_valid &&
                   legacy_cursor.cs.position_update &&
                   legacy_cursor.cs.display_id == -1,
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
  ok &= Expect(parsed_host.from_json(advertised.to_json()) &&
                   std::string(parsed_host.i.app_version) == "1.5.3-20260928",
               "host factory should advertise the app version");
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
                     std::string(parsed_host.i.host_name) == "Legacy" &&
                     parsed_host.i.display_num == 1 &&
                     parsed_host.i.right[0] == 1920 && parsed_host.i.bottom[0] == 1080,
                 "missing or invalid platform must be unknown without losing host info");
    crossdesk::FreeRemoteAction(parsed_host);
  }
  advertised = crossdesk::MakeHostInformation("Legacy", {}, false);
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

  // 17 is touch_frame and 18/19 are the microphone messages.
  ok &= Expect(static_cast<int>(crossdesk::ControlType::pen_input) == 20 &&
                   crossdesk::pen_in_range == 1 && crossdesk::pen_in_contact == 2 &&
                   crossdesk::pen_barrel == 4 && crossdesk::pen_eraser == 8 &&
                   crossdesk::pen_canceled == 16,
               "pen wire values changed");

  crossdesk::RemoteAction pen{};
  pen.type = crossdesk::ControlType::pen_input;
  pen.pointer_sequence = 77;
  pen.pen.display_id = 1;
  pen.pen.sample_count = 2;
  pen.pen.samples[0] = {0.25f, 0.5f, -1.0f, 0.5f, 1.0f, 0.75f, 100u,
                        crossdesk::pen_in_range, -1.0f};
  pen.pen.samples[1] = {0.3f, 0.55f, 0.625f, 1.0f, 3.0f, 0.0f, 4266u,
                        crossdesk::pen_in_range | crossdesk::pen_in_contact |
                            crossdesk::pen_barrel, 1.5f};
  crossdesk::RemoteAction parsed_pen{};
  ok &= Expect(parsed_pen.from_json(pen.to_json()) &&
                   parsed_pen.type == crossdesk::ControlType::pen_input &&
                   parsed_pen.pointer_sequence == 77 &&
                   parsed_pen.pen.display_id == 1 &&
                   parsed_pen.pen.sample_count == 2 &&
                   std::memcmp(parsed_pen.pen.samples, pen.pen.samples,
                               2 * sizeof(crossdesk::PenSample)) == 0,
               "pen JSON round trip changed fields");

  crossdesk::RemoteAction empty_pen{};
  empty_pen.type = crossdesk::ControlType::pen_input;
  ok &= Expect(empty_pen.to_json().empty(),
               "pen input without samples should not be serialized");

  ok &= Expect(parsed_pen.from_json(
                   "{\"type\":20,\"pen\":{\"samples\":[[0,0,0,0,0,0,0,0]]}}") &&
                   parsed_pen.pen.samples[0].roll == -1.0f,
               "pen samples without roll should report it as unknown");
  ok &= Expect(parsed_pen.from_json(
                   "{\"type\":20,\"pen\":{\"samples\":[[0,0,0,0,0,0,0,0,7]]}}") &&
                   parsed_pen.pen.samples[0].roll == 0.0f,
               "a full barrel turn should wrap to zero");
  ok &= Expect(!parsed_pen.from_json(
                   "{\"type\":20,\"pen\":{\"samples\":[[0,0,0,0,0,0,0,0,\"x\"]]}}"),
               "a malformed roll should be rejected");
  // Newer senders may append sample fields and unknown flag bits.
  ok &= Expect(parsed_pen.from_json(
                   "{\"type\":20,\"pen\":{\"samples\":"
                   "[[2,-1,9,7,6.5,-3,5,1026,-1,\"future\"]]}}") &&
                   parsed_pen.pen.display_id == -1 &&
                   parsed_pen.pointer_sequence == 0 &&
                   parsed_pen.pen.samples[0].x == 1.0f &&
                   parsed_pen.pen.samples[0].y == 0.0f &&
                   parsed_pen.pen.samples[0].pressure == 1.0f &&
                   parsed_pen.pen.samples[0].altitude > 1.57f &&
                   parsed_pen.pen.samples[0].altitude < 1.58f &&
                   parsed_pen.pen.samples[0].azimuth == 0.0f &&
                   parsed_pen.pen.samples[0].hover_distance == -1.0f &&
                   parsed_pen.pen.samples[0].flags ==
                       (crossdesk::pen_in_range | crossdesk::pen_in_contact),
               "pen decoder should clamp values and ignore future extensions");

  for (const auto& samples : std::vector<std::string>{
           "[]", "{}", "[[0.5,0.5,0,0,0,0,0]]", "[[\"x\",0.5,0,0,0,0,0,0]]",
           "[[0.5,0.5,0,0,0,0,-1,0]]", "[[0.5,0.5,0,0,0,0,0,-2]]",
           "[[0.5,0.5,0,0,0,0,4294967296,0]]", "[[0.5,0.5,0,0,0,0,0.5,0]]",
           "[[0.5,0.5,null,0,0,0,0,0]]"}) {
    ok &= Expect(!parsed_pen.from_json("{\"type\":20,\"pen\":{\"samples\":" +
                                       samples + "}}"),
                 "malformed pen samples should be rejected");
  }
  std::string too_many = "[";
  for (std::size_t index = 0; index <= crossdesk::kMaxPenSamples; ++index)
    too_many += std::string(index ? "," : "") + "[0.5,0.5,0,0,0,0,0,0]";
  too_many += "]";
  ok &= Expect(!parsed_pen.from_json("{\"type\":20,\"pen\":{\"samples\":" +
                                     too_many + "}}"),
               "oversized pen batches should be rejected");
  for (const auto& seq : std::vector<std::string>{"-1", "1.5", "\"7\"", "null"}) {
    ok &= Expect(!parsed_pen.from_json("{\"type\":20,\"pen\":{\"seq\":" + seq +
                                       ",\"samples\":[[0,0,0,0,0,0,0,0]]}}"),
                 "malformed pen sequences should be rejected");
  }
  ok &= Expect(pen.to_json().size() < 260,
               "pen samples should be serialized compactly");
  ok &= Expect(!parsed_pen.from_json("{\"type\":20,\"pen\":{\"display_id\":-2,"
                                     "\"samples\":[[0,0,0,0,0,0,0,0]]}}"),
               "invalid pen display should be rejected");

  advertised = crossdesk::MakeHostInformation("Host", {}, false);
  ok &= Expect(advertised.to_json().find("pen") == std::string::npos,
               "hosts without pen support must keep legacy host information");
  advertised.i.supports_pen_input = true;
  advertised.i.pen_input_version = crossdesk::kPenInputVersion;
  ok &= Expect(parsed_host.from_json(advertised.to_json()) &&
                   parsed_host.i.supports_pen_input &&
                   parsed_host.i.pen_input_version == crossdesk::kPenInputVersion,
               "pen capability should survive a host information round trip");
  crossdesk::FreeRemoteAction(parsed_host);
  crossdesk::FreeRemoteAction(advertised);
  for (const auto& pen_field : std::vector<std::string>{
           "", ",\"supports_pen_input\":false,\"pen_input_version\":1",
           ",\"supports_pen_input\":true", ",\"supports_pen_input\":1,\"pen_input_version\":1",
           ",\"supports_pen_input\":true,\"pen_input_version\":0",
           ",\"supports_pen_input\":true,\"pen_input_version\":\"1\""}) {
    ok &= Expect(parsed_host.from_json(
                     "{\"type\":3,\"host_info\":{\"host_name\":\"Legacy\","
                     "\"display_num\":0,\"displays\":[]" + pen_field + "}}") &&
                     !parsed_host.i.supports_pen_input &&
                     parsed_host.i.pen_input_version == 0,
                 "missing or malformed pen capability must mean unsupported");
    crossdesk::FreeRemoteAction(parsed_host);
  }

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
