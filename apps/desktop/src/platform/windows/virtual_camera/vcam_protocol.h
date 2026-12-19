#ifndef CROSSDESK_VCAM_PROTOCOL_H_
#define CROSSDESK_VCAM_PROTOCOL_H_

#include <cstdint>

// Wire contract between the interactive CrossDesk host (pipe server) and the
// CrossDesk virtual camera COM source loaded by the Windows Camera Frame
// Server. Keep this header free of Windows headers so tests and the host
// backend can share it.
namespace crossdesk::vcam {

inline constexpr uint32_t kProtocolVersion = 1;
inline constexpr uint32_t kMagicRequest = 0x31514552u;  // "REQ1"
inline constexpr uint32_t kMagicFrame = 0x31435643u;    // "CVC1"
inline constexpr uint32_t kFourccNV12 = 0x3231564Eu;    // "NV12"
inline constexpr uint32_t kWireWidth = 640;
inline constexpr uint32_t kWireHeight = 480;
inline constexpr uint32_t kWireFpsNum = 30;
inline constexpr uint32_t kWireFpsDen = 1;
inline constexpr uint32_t kWireFrameBytes =
    kWireWidth * kWireHeight * 3 / 2;
inline constexpr uint32_t kMaxPayloadBytes = 1920u * 1080u * 3 / 2u;
inline constexpr uint32_t kMaxPipeInstances = 8;
inline constexpr wchar_t kPipeNamePrefix[] = L"\\\\.\\pipe\\CrossDesk.VCam.";

enum FrameFlags : uint16_t {
  kFlagFrameValid = 1u << 0,
  kFlagNewFrame = 1u << 1,
  kFlagStopping = 1u << 2,
};

#pragma pack(push, 1)
struct FrameHeader {
  uint32_t magic;
  uint16_t version;
  uint16_t flags;
  uint32_t fourcc;
  uint32_t width;
  uint32_t height;
  uint32_t stride;
  uint32_t fps_num;
  uint32_t fps_den;
  uint32_t byte_length;
  uint32_t sequence;
  uint64_t timestamp_qpc;
  uint64_t timestamp_us;
};
#pragma pack(pop)
static_assert(sizeof(FrameHeader) == 56, "vcam frame header layout changed");

inline constexpr bool IsValidFrameHeader(const FrameHeader& header) {
  if (header.magic != kMagicFrame || header.version != kProtocolVersion ||
      header.fourcc != kFourccNV12 || header.width != kWireWidth ||
      header.height != kWireHeight || header.stride != kWireWidth ||
      header.fps_num != kWireFpsNum || header.fps_den != kWireFpsDen)
    return false;
  if ((header.flags & kFlagFrameValid) == 0) return header.byte_length == 0;
  return header.byte_length == kWireFrameBytes &&
         header.byte_length <= kMaxPayloadBytes;
}

}  // namespace crossdesk::vcam

#endif  // CROSSDESK_VCAM_PROTOCOL_H_
