#include "features/port_forward/port_forward_protocol.h"

#include <algorithm>

namespace crossdesk::port_forward {
namespace {
void PutU16(std::uint8_t* out, std::uint16_t value) {
  out[0] = static_cast<std::uint8_t>(value >> 8);
  out[1] = static_cast<std::uint8_t>(value & 0xFF);
}
void PutU32(std::uint8_t* out, std::uint32_t value) {
  out[0] = static_cast<std::uint8_t>(value >> 24);
  out[1] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  out[2] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  out[3] = static_cast<std::uint8_t>(value & 0xFF);
}
std::uint16_t GetU16(const std::uint8_t* in) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(in[0]) << 8) |
                                    in[1]);
}
std::uint32_t GetU32(const std::uint8_t* in) {
  return (static_cast<std::uint32_t>(in[0]) << 24) |
         (static_cast<std::uint32_t>(in[1]) << 16) |
         (static_cast<std::uint32_t>(in[2]) << 8) | in[3];
}
bool PayloadIsCode(const std::vector<std::uint8_t>& payload) {
  if (payload.empty() || payload.size() > 64) return false;
  for (auto value : payload) {
    const bool allowed = (value >= 'a' && value <= 'z') ||
                         (value >= '0' && value <= '9') || value == '_';
    if (!allowed) return false;
  }
  return true;
}
}  // namespace

bool EncodeFrame(const Frame& frame, std::vector<std::uint8_t>* out) {
  if (!out) return false;
  std::size_t limit = kMaxControlPayload;
  switch (frame.type) {
    case FrameType::Data:
      limit = kMaxDataPayload;
      break;
    case FrameType::Open:
    case FrameType::OpenOk:
    case FrameType::OpenError:
    case FrameType::Window:
    case FrameType::Fin:
    case FrameType::Reset:
      break;
    default:
      return false;
  }
  if (frame.channel == 0 || frame.payload.size() > limit) return false;
  if (frame.type == FrameType::Data && frame.payload.empty()) return false;
  out->resize(kFrameHeaderSize + frame.payload.size());
  auto* data = out->data();
  PutU32(data, kWireMagic);
  data[4] = kWireVersion;
  data[5] = static_cast<std::uint8_t>(frame.type);
  PutU16(data + 6, 0);
  PutU32(data + 8, frame.channel);
  PutU32(data + 12, static_cast<std::uint32_t>(frame.payload.size()));
  if (!frame.payload.empty())
    std::copy(frame.payload.begin(), frame.payload.end(),
              data + kFrameHeaderSize);
  return true;
}

bool DecodeFrame(const std::uint8_t* data, std::size_t size, Frame* out) {
  if (!data || !out || size < kFrameHeaderSize || size > kMaxFrameSize)
    return false;
  if (GetU32(data) != kWireMagic || data[4] != kWireVersion) return false;
  if (GetU16(data + 6) != 0) return false;
  const auto raw_type = data[5];
  if (raw_type < static_cast<std::uint8_t>(FrameType::Open) ||
      raw_type > static_cast<std::uint8_t>(FrameType::Reset))
    return false;
  const auto channel = GetU32(data + 8);
  const auto payload_size = GetU32(data + 12);
  if (channel == 0 ||
      static_cast<std::size_t>(payload_size) != size - kFrameHeaderSize)
    return false;
  Frame frame;
  frame.type = static_cast<FrameType>(raw_type);
  frame.channel = channel;
  frame.payload.assign(data + kFrameHeaderSize, data + size);
  switch (frame.type) {
    case FrameType::Open: {
      std::uint16_t port = 0;
      std::string host;
      if (!DecodeOpenPayload(frame.payload, &port, &host)) return false;
      break;
    }
    case FrameType::OpenOk:
    case FrameType::Fin:
      if (!frame.payload.empty()) return false;
      break;
    case FrameType::OpenError:
    case FrameType::Reset:
      if (!PayloadIsCode(frame.payload)) return false;
      break;
    case FrameType::Data:
      if (frame.payload.empty() || frame.payload.size() > kMaxDataPayload)
        return false;
      break;
    case FrameType::Window: {
      std::uint32_t increment = 0;
      if (!DecodeWindowPayload(frame.payload, &increment)) return false;
      break;
    }
    default:
      return false;
  }
  *out = std::move(frame);
  return true;
}

bool EncodeOpenPayload(std::uint16_t port, const std::string& host,
                       std::vector<std::uint8_t>* out) {
  if (!out || port == 0 || host.empty() || host.size() > 253) return false;
  out->resize(4 + host.size());
  PutU16(out->data(), port);
  PutU16(out->data() + 2, static_cast<std::uint16_t>(host.size()));
  std::copy(host.begin(), host.end(), out->data() + 4);
  return true;
}

bool DecodeOpenPayload(const std::vector<std::uint8_t>& payload,
                       std::uint16_t* port, std::string* host) {
  if (!port || !host || payload.size() < 4) return false;
  const auto raw_port = GetU16(payload.data());
  const auto host_size = GetU16(payload.data() + 2);
  if (raw_port == 0 || host_size == 0 || host_size > 253 ||
      payload.size() != 4 + static_cast<std::size_t>(host_size))
    return false;
  *port = raw_port;
  host->assign(reinterpret_cast<const char*>(payload.data() + 4), host_size);
  return true;
}

bool EncodeWindowPayload(std::uint32_t increment,
                         std::vector<std::uint8_t>* out) {
  if (!out || increment == 0 || increment > kMaxWindow) return false;
  out->resize(4);
  PutU32(out->data(), increment);
  return true;
}

bool DecodeWindowPayload(const std::vector<std::uint8_t>& payload,
                         std::uint32_t* increment) {
  if (!increment || payload.size() != 4) return false;
  const auto value = GetU32(payload.data());
  if (value == 0 || value > kMaxWindow) return false;
  *increment = value;
  return true;
}

bool ValidResetCode(const std::string& code) {
  if (code.empty() || code.size() > 64) return false;
  return std::all_of(code.begin(), code.end(), [](unsigned char value) {
    return (value >= 'a' && value <= 'z') || (value >= '0' && value <= '9') ||
           value == '_';
  });
}

}  // namespace crossdesk::port_forward
