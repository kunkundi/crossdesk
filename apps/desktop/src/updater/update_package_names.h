#pragma once

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace crossdesk::updater {

inline constexpr char kDownloadOrigin[] = "https://downloads.crossdesk.cn";

// Shared by the updater and lightweight version checker, including HarmonyOS.
namespace detail {
enum class LinuxPackageFormat { kDeb, kArch };

inline bool ReadLinuxPackageFormat(const std::filesystem::path& directory, LinuxPackageFormat* format) {
  std::ifstream marker(directory / "package-format");
  if (!marker) {
    // Existing DEB packages predate the marker.
    *format = LinuxPackageFormat::kDeb;
    return true;
  }
  std::string value;
  if (!std::getline(marker, value)) return false;
  if (value == "deb") {
    *format = LinuxPackageFormat::kDeb;
    return true;
  }
  if (value == "arch") {
    *format = LinuxPackageFormat::kArch;
    return true;
  }
  return false;
}

inline std::string LinuxPlatformKeyFor(const std::filesystem::path& directory, const std::string& architecture) {
  if (architecture != "amd64" && architecture != "arm64") return {};
  std::ifstream marker(directory / "package-name");
  std::string package;
  if (!std::getline(marker, package)) return {};
  std::string key = "linux-" + architecture;
  if (package == "crossdesk-virtual-desktop-xfce") key += "-virtual-desktop-xfce";
  else if (package != "crossdesk") return {};
  LinuxPackageFormat format;
  if (!ReadLinuxPackageFormat(directory, &format)) return {};
  if (format == LinuxPackageFormat::kArch) key += "-arch";
  return key;
}

inline std::string ExpectedFilename(const std::string& platform, const std::string& version) {
  if (version.empty() || version.find_first_not_of("0123456789.-") != std::string::npos)
    throw std::runtime_error("Invalid release filename version");
  if (platform == "windows-x64") return "crossdesk-win-x64-v" + version + ".exe";
  if (platform == "windows-x86") return "crossdesk-win-x86-v" + version + ".exe";
  if (platform == "windows-x64-portable")
    return "crossdesk-win-x64-portable-v" + version + ".zip";
  if (platform == "windows-x86-portable")
    return "crossdesk-win-x86-portable-v" + version + ".zip";
  if (platform == "macos-x64" || platform == "macos-arm64")
    return "crossdesk-" + platform + "-v" + version + ".pkg";
  for (const std::string arch : {"amd64", "arm64"}) {
    if (platform == "linux-" + arch)
      return "crossdesk-linux-" + arch + "-v" + version + ".deb";
    if (platform == "linux-" + arch + "-arch")
      return "crossdesk-linux-" + arch + "-v" + version + ".pkg.tar.zst";
    if (platform == "linux-" + arch + "-virtual-desktop-xfce")
      return "crossdesk-virtual-desktop-xfce-linux-" + arch + "-v" + version + ".deb";
    if (platform == "linux-" + arch + "-virtual-desktop-xfce-arch")
      return "crossdesk-virtual-desktop-xfce-linux-" + arch + "-v" + version + ".pkg.tar.zst";
  }
  throw std::runtime_error("Unsupported update platform");
}
}  // namespace detail

inline std::string PackageFilename(const std::string& platform, const std::string& version) {
  return detail::ExpectedFilename(platform, version);
}

inline std::string LinuxPlatformKey(const std::filesystem::path& executable_directory,
                             const std::string& architecture) {
  return detail::LinuxPlatformKeyFor(executable_directory, architecture);
}

}  // namespace crossdesk::updater
