/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-01
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _FILE_TRANSFER_FORMAT_H_
#define _FILE_TRANSFER_FORMAT_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "stream_names.h"

namespace crossdesk {

inline constexpr uint32_t kFileChunkMagic = 0x4A4E544D;  // 'JNTM'
inline constexpr uint32_t kFileAckMagic = 0x4A4E5443;    // 'JNTC'
// Legacy senders check the rejection bit (0x02) before the completion bit.
// Keep the 28-byte ACK and distinguish a full receiver from a generic rejection.
inline constexpr uint32_t kFileIncomingLimitAck = 0x03;
// Optional, separate acknowledgement advertising room for a larger sender window.
inline constexpr uint32_t kFileLargeWindowAck = 0x04;
inline constexpr uint8_t kFileCancelFlag = 0x04;

#pragma pack(push, 1)
struct FileChunkHeader {
  uint32_t magic;
  uint32_t file_id;
  uint64_t offset;
  uint64_t total_size;
  uint32_t chunk_size;
  uint16_t name_len;
  uint8_t flags;
};

struct FileTransferAck {
  uint32_t magic;
  uint32_t file_id;
  uint64_t acked_offset;
  uint64_t total_size;
  uint32_t flags;
};
#pragma pack(pop)

static_assert(sizeof(FileChunkHeader) == 31,
              "FileChunkHeader wire layout must remain stable");
static_assert(sizeof(FileTransferAck) == 28,
              "FileTransferAck wire layout must remain stable");

inline bool IsFilePayload(std::string_view stream, const char* data, size_t size) {
  return (stream == kFileStream && size > sizeof(FileChunkHeader)) ||
         (stream == kClipboardFilesStream && size > 5 && data &&
          static_cast<unsigned char>(data[0]) == kClipboardFileChunk);
}

struct FileChunkView {
  FileChunkHeader header{};
  std::string file_name;
  const char* payload = nullptr;
  std::size_t payload_size = 0;
};

std::vector<char> EncodeFileChunk(uint32_t file_id, uint64_t offset,
                                  uint64_t total_size, const char* data,
                                  uint32_t data_size,
                                  const std::string* file_name, bool is_first,
                                  bool is_last);

bool DecodeFileChunk(const char* data, std::size_t size,
                     FileChunkView* output);

// A header-only cancellation travels on the same reliable stream as chunks.
std::vector<char> EncodeFileCancel(uint32_t file_id, uint64_t total_size);

std::array<char, sizeof(FileTransferAck)> EncodeFileTransferAck(
    const FileTransferAck& ack);

bool DecodeFileTransferAck(const char* data, std::size_t size,
                           FileTransferAck* output);

}  // namespace crossdesk

#endif
