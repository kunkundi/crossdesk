#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>

#include "thumbnail_directory.h"

#ifdef __APPLE__
#include <pwd.h>
#include <unistd.h>

#include "platform/path_backend.h"
#endif

namespace {

bool VerifyDirectoryCreationFailureIsReported(const std::filesystem::path& root) {
  const auto blocker = root / "not-a-directory";
  {
    std::ofstream file(blocker);
    if (!file) {
      std::cerr << "failed to create blocking file\n";
      return false;
    }
  }

  const auto file_error = crossdesk::EnsureThumbnailDirectory(blocker);
  if (!file_error) {
    std::cerr << "blocking file unexpectedly accepted as a directory\n";
    return false;
  }
  const auto parent_error =
      crossdesk::EnsureThumbnailDirectory(blocker / "thumbnails");
  if (!parent_error) {
    std::cerr << "file parent unexpectedly accepted as a directory\n";
    return false;
  }
  return true;
}

bool VerifyDirectoryCreationIsIdempotent(const std::filesystem::path& root) {
  const auto directory = root / "cache" / "thumbnails";
  if (const auto error = crossdesk::EnsureThumbnailDirectory(directory)) {
    std::cerr << "failed to create thumbnail directory: " << error.message() << "\n";
    return false;
  }
  if (const auto error = crossdesk::EnsureThumbnailDirectory(directory)) {
    std::cerr << "existing thumbnail directory was rejected: " << error.message() << "\n";
    return false;
  }
  if (!std::filesystem::is_directory(directory)) {
    std::cerr << "thumbnail directory was not created\n";
    return false;
  }
  return true;
}

#ifdef __APPLE__
bool VerifyMacHomeFallback() {
  const char* home_value = std::getenv("HOME");
  const char* cache_value = std::getenv("XDG_CACHE_HOME");
  const std::optional<std::string> saved_home = home_value
      ? std::optional<std::string>(home_value) : std::nullopt;
  const std::optional<std::string> saved_cache = cache_value
      ? std::optional<std::string>(cache_value) : std::nullopt;
  const auto* user = getpwuid(getuid());
  if (!user || !user->pw_dir || !*user->pw_dir) {
    std::cerr << "failed to resolve current user's home directory\n";
    return false;
  }
  const std::filesystem::path expected_home(user->pw_dir);
  const auto restore_environment = [](const char* name,
                                      const std::optional<std::string>& value) {
    if (value) setenv(name, value->c_str(), 1);
    else unsetenv(name);
  };
  if (setenv("HOME", "", 1) != 0 || unsetenv("XDG_CACHE_HOME") != 0) {
    restore_environment("HOME", saved_home);
    restore_environment("XDG_CACHE_HOME", saved_cache);
    std::cerr << "failed to prepare missing HOME environment\n";
    return false;
  }

  const auto cache = crossdesk::platform::GetCachePath("CrossDesk");
  restore_environment("HOME", saved_home);
  restore_environment("XDG_CACHE_HOME", saved_cache);
  if (cache != expected_home / ".cache" / "CrossDesk") {
    std::cerr << "missing HOME did not fall back to the account home directory\n";
    return false;
  }
  return true;
}
#endif

}  // namespace

int main() {
  std::error_code error;
  const auto temp = std::filesystem::temp_directory_path(error);
  if (error) {
    std::cerr << "failed to resolve temporary directory: " << error.message() << "\n";
    return 1;
  }
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto root = temp / ("crossdesk-thumbnail-directory-" + std::to_string(stamp));
  if (!std::filesystem::create_directories(root, error) || error) {
    std::cerr << "failed to create test directory: " << error.message() << "\n";
    return 1;
  }

  bool ok = VerifyDirectoryCreationFailureIsReported(root) &&
            VerifyDirectoryCreationIsIdempotent(root);
#ifdef __APPLE__
  ok = VerifyMacHomeFallback() && ok;
#endif
  std::filesystem::remove_all(root, error);
  if (!ok || error) {
    if (error) std::cerr << "failed to clean test directory: " << error.message() << "\n";
    return 1;
  }
  std::cout << "Thumbnail directory failure handling passed.\n";
  return 0;
}
