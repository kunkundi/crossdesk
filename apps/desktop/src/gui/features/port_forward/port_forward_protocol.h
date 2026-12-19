/*
 * CrossDesk port mapping wire protocol.
 *
 * The tunnel rides one MiniRTC reliable data stream. Every data channel frame
 * is a complete, self-describing message; MiniRTC/KCP preserves message
 * boundaries. Each frame opens with a fixed 16-byte header in network byte
 * order, followed by its payload.
 */

#ifndef CROSSDESK_GUI_FEATURES_PORT_FORWARD_PORT_FORWARD_PROTOCOL_H_
#define CROSSDESK_GUI_FEATURES_PORT_FORWARD_PORT_FORWARD_PROTOCOL_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace crossdesk::port_forward {

inline constexpr std::uint32_t kWireMagic = 0x43445046u;  // "CDPF"
inline constexpr std::uint8_t kWireVersion = 1;
inline constexpr std::size_t kFrameHeaderSize = 16;
inline constexpr std::size_t kMaxDataPayload = 16 * 1024;
inline constexpr std::size_t kMaxControlPayload = 273;
inline constexpr std::size_t kMaxFrameSize = kFrameHeaderSize + kMaxDataPayload;
inline constexpr std::uint32_t kInitialWindow = 256 * 1024;
inline constexpr std::uint32_t kWindowUpdateThreshold = 32 * 1024;
inline constexpr std::uint32_t kMaxWindow = 4 * kInitialWindow;
inline constexpr std::uint32_t kOpenTimeoutMs = 12000;

enum class FrameType : std::uint8_t {
  Open = 1,
  OpenOk = 2,
  OpenError = 3,
  Data = 4,
  Window = 5,
  Fin = 6,
  Reset = 7,
};

struct Frame {
  FrameType type = FrameType::Open;
  std::uint32_t channel = 0;
  std::vector<std::uint8_t> payload;
};

// Serializes one frame. Returns false when the frame cannot be represented.
bool EncodeFrame(const Frame& frame, std::vector<std::uint8_t>* out);
// Validates and decodes one complete transport message. Returns false for
// malformed, oversized, or unknown frames.
bool DecodeFrame(const std::uint8_t* data, std::size_t size, Frame* out);

// OPEN: 2-byte port + 2-byte host length + UTF-8 host.
bool EncodeOpenPayload(std::uint16_t port, const std::string& host,
                       std::vector<std::uint8_t>* out);
bool DecodeOpenPayload(const std::vector<std::uint8_t>& payload,
                       std::uint16_t* port, std::string* host);
bool EncodeWindowPayload(std::uint32_t increment,
                         std::vector<std::uint8_t>* out);
bool DecodeWindowPayload(const std::vector<std::uint8_t>& payload,
                         std::uint32_t* increment);
bool ValidResetCode(const std::string& code);

}  // namespace crossdesk::port_forward

#endif  // CROSSDESK_GUI_FEATURES_PORT_FORWARD_PORT_FORWARD_PROTOCOL_H_
