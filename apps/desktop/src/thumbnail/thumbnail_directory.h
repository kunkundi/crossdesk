#ifndef CROSSDESK_THUMBNAIL_DIRECTORY_H_
#define CROSSDESK_THUMBNAIL_DIRECTORY_H_

#include <filesystem>
#include <system_error>

namespace crossdesk {

inline std::error_code EnsureThumbnailDirectory(
    const std::filesystem::path& directory) {
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (error) return error;
  if (!std::filesystem::is_directory(directory, error) && !error)
    error = std::make_error_code(std::errc::not_a_directory);
  return error;
}

}  // namespace crossdesk

#endif  // CROSSDESK_THUMBNAIL_DIRECTORY_H_
