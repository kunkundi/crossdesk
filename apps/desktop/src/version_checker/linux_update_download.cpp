#include "linux_update_download.h"

#include <nlohmann/json.hpp>

#include "updater/update_package_names.h"

namespace crossdesk {

std::string LinuxUpdateDownloadUrl(const nlohmann::json& manifest,
                                   const VersionInfo& latest,
                                   const std::string& architecture,
                                   const std::filesystem::path& executable_dir) {
  const std::string fallback = "https://github.com/kunkundi/crossdesk/releases";
  if ((architecture != "amd64" && architecture != "arm64") ||
      executable_dir.empty()) {
    return fallback;
  }

  const std::string platform = updater::LinuxPlatformKey(executable_dir, architecture);
  if (platform.empty()) return fallback;
  std::string filename;
  try {
    filename = updater::PackageFilename(platform, latest.version);
  } catch (const std::exception&) {
    return fallback;
  }

  try {
    const auto& download = manifest.at("downloads").at(platform);
    const auto version = ParseVersionInfoJSON(download.dump());
    // A partial release can leave older downloads in the merged manifest.
    if (!version || version->version != latest.version ||
        IsNewerVersionWithMetadata(version->version, latest.version,
                                   latest.release_date, latest.patch)) {
      return fallback;
    }
    const std::string url = std::string(updater::kDownloadOrigin) + "/" + filename;
    // Verify the variant and package format in the asset name too, not just
    // the manifest key.
    if (download.at("filename") == filename && download.at("url") == url) {
      return url;
    }
  } catch (const nlohmann::json::exception&) {
  }
  return fallback;
}

}  // namespace crossdesk
