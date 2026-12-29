#ifndef CROSSDESK_FILE_DIGEST_H_
#define CROSSDESK_FILE_DIGEST_H_

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace crossdesk::file_transfer {

struct FileDigest {
  std::string full, prefix;
  uint64_t size = 0;
};

// SHA-256 of the whole file and, when requested, its first prefix bytes.
// Cancellation, changes in length or timestamp, and read errors fail the scan.
std::optional<FileDigest> HashFile(const std::filesystem::path& path, uint64_t prefix = 0,
                                   const std::function<bool()>& cancelled = {});

// 128 random bits as lowercase hex. An empty result disables negotiation.
std::string RandomToken();

}  // namespace crossdesk::file_transfer

#endif
