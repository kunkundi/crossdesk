#include "version_checker.h"
#include "linux_update_download.h"
#include "updater/update_package_names.h"

#include <nlohmann/json.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

bool ExpectEqual(const std::string& name, bool actual, bool expected) {
  if (actual == expected) {
    return true;
  }

  std::cerr << name << " mismatch\n"
            << "  expected: " << expected << "\n"
            << "  actual:   " << actual << "\n";
  return false;
}

}  // namespace

int main() {
  bool ok = true;

  ok &= ExpectEqual("new patch-before-date is newer",
                    crossdesk::IsNewerVersionWithMetadata(
                        "v1.3.5-20260529", "v1.3.5-1-20260529", "", -1),
                    true);
  ok &= ExpectEqual("larger patch wins regardless of date",
                    crossdesk::IsNewerVersionWithMetadata(
                        "v1.3.5-2-20260530", "v1.3.5-3-20260529", "", -1),
                    true);
  ok &= ExpectEqual("smaller patch loses regardless of date",
                    crossdesk::IsNewerVersionWithMetadata(
                        "v1.3.5-3-20260529", "v1.3.5-2-20260530", "", -1),
                    false);
  ok &= ExpectEqual("old date-before-patch remains supported",
                    crossdesk::IsNewerVersionWithMetadata(
                        "v1.3.5-20260529-1", "v1.3.5-20260529-2", "", -1),
                    true);
  ok &= ExpectEqual("metadata patch overrides date",
                    crossdesk::IsNewerVersionWithMetadata(
                        "v1.3.5-9-20260530", "v1.3.5", "2026-05-31", 10),
                    true);
  ok &= ExpectEqual("date alone does not update same version",
                    crossdesk::IsNewerVersionWithMetadata(
                        "v1.3.5-20260529", "v1.3.5-20260530", "", -1),
                    false);
  ok &= ExpectEqual("numeric version still wins",
                    crossdesk::IsNewerVersionWithMetadata(
                        "v1.3.5-9-20260529", "v1.3.6-1-20260529", "", -1),
                    true);

  const auto info =
      crossdesk::ParseVersionInfo({{"latest_version", "v1.3.5-20260529"},
                                   {"patch", "10"},
                                   {"releaseName", "Release"},
                                   {"releaseNotes", "Changes"},
                                   {"releaseDate", "2026-05-29"}});
  ok &= ExpectEqual("valid metadata is normalized and retained",
                    info && info->version == "1.3.5-20260529" &&
                        info->patch == 10 && info->release_name == "Release" &&
                        info->release_notes == "Changes" &&
                        info->release_date == "2026-05-29",
                    true);
  const auto legacy = crossdesk::ParseVersionInfo({{"version", "1.3.6"}});
  ok &= ExpectEqual("legacy version field is supported",
                    legacy && legacy->version == "1.3.6" && legacy->patch == -1,
                    true);
  for (const auto& json :
       std::vector<nlohmann::json>{nullptr,
                                   nlohmann::json::array(),
                                   nlohmann::json::object(),
                                   {{"version", false}},
                                   {{"version", ""}},
                                   {{"version", "unknown"}},
                                   {{"version", "1..2"}},
                                   {{"version", ".1.2"}},
                                   {{"version", "1.2."}},
                                   {{"version", "1.2-"}},
                                   {{"version", "999999999999999999999.2"}}}) {
    ok &= ExpectEqual("invalid response is a failed check: " + json.dump(),
                      crossdesk::ParseVersionInfo(json).has_value(), false);
  }
  const auto malformed_optional = crossdesk::ParseVersionInfo(
      {{"version", "1.3.5"},
       {"patch", std::numeric_limits<uint64_t>::max()},
       {"releaseName", nullptr},
       {"releaseNotes", 123}});
  ok &= ExpectEqual("bad optional metadata does not leak into later checks",
                    malformed_optional && malformed_optional->patch == -1 &&
                        malformed_optional->release_name.empty() &&
                        malformed_optional->release_notes.empty(),
                    true);
  ok &= ExpectEqual("plain comparison has no hidden metadata from prior checks",
                    crossdesk::IsNewerVersion("1.3.5", "1.3.5"), false);

  const auto release = crossdesk::ParseVersionInfoJSON(
      R"({"latest_version":"v1.5.3-20260928","patch":2})");
  ok &= ExpectEqual("shared release JSON parser",
                    release.has_value(), true);
  if (release) {
    for (const auto& version : {"1.5.3-2-20260927", "1.5.3-3-20260928", "1.6.0"}) {
      ok &= ExpectEqual(std::string("no remote update for ") + version,
                        crossdesk::AvailableAppUpdate(version, *release).has_value(),
                        false);
    }
    for (const auto& version : {"", " ", "unknown", "ios-native", "1..5", "1.5-"}) {
      ok &= ExpectEqual(std::string("unavailable peer version is legacy: ") + version,
                        !crossdesk::IsValidAppVersion(version) &&
                            crossdesk::AvailableAppUpdate(version, *release) == "1.5.3-2",
                        true);
    }
    for (const auto& version : {"1.5.2", "v1.5.3-20260928", "1.5.3-1-20260929",
                               "1.5.3-20260928-1"}) {
      ok &= ExpectEqual(std::string("remote update includes metadata patch for ") + version,
                        crossdesk::AvailableAppUpdate(version, *release) == "1.5.3-2",
                        true);
    }
  }
  ok &= ExpectEqual("legacy peer cannot supply a missing latest release label",
                    crossdesk::AvailableAppUpdate("", crossdesk::VersionInfo{}).has_value(),
                    false);
  for (const auto& response : {"", "not JSON", "{}", "[]",
                               R"({"version":null})", R"({"version":"unknown"})"}) {
    ok &= ExpectEqual("invalid release response gives no update",
                      crossdesk::ParseVersionInfoJSON(response).has_value(), false);
  }

  const auto mobile_manifest = R"({"latest_version":"99.0.0","patch":99,
    "downloads":{"ios-arm64":{"version":"0.0.2-20261002"},
                 "android-arm64":{"version":"1.6.0-2-20261002"}}})";
  ok &= ExpectEqual("iOS uses its own release", crossdesk::CheckPlatformAppUpdate(
      "0.0.1", mobile_manifest, "ios-arm64") == "0.0.2", true);
  ok &= ExpectEqual("Android uses its own release and inline patch",
      crossdesk::CheckPlatformAppUpdate("1.6.0", mobile_manifest, "android-arm64") == "1.6.0-2", true);
  for (const auto& version : {"1.6.0-2", "1.6.0-3", "1.7.0"}) {
    ok &= ExpectEqual("desktop patch cannot affect mobile comparison",
        crossdesk::CheckPlatformAppUpdate(version, mobile_manifest, "android-arm64") == "", true);
  }
  ok &= ExpectEqual("mobile build date does not count as update",
      crossdesk::CheckPlatformAppUpdate("0.0.2-20261001", mobile_manifest, "ios-arm64") == "", true);
  ok &= ExpectEqual("invalid installed version is a failed local check",
      crossdesk::CheckPlatformAppUpdate("", mobile_manifest, "ios-arm64").has_value(), false);
  for (const auto& response : {"not JSON", "[]", R"({"version":"99.0.0"})",
      R"({"downloads":[]})", R"({"downloads":{"ios-arm64":null}})",
      R"({"downloads":{"android-arm64":{"version":"99.0.0"}}})",
      R"({"downloads":{"ios-arm64":{"url":"https://example.com/app.zip"}}})",
      R"({"downloads":{"ios-arm64":{"version":"invalid"}}})"}) {
    ok &= ExpectEqual("missing mobile metadata never falls back to desktop",
        crossdesk::CheckPlatformAppUpdate("0.0.1", response, "ios-arm64").has_value(), false);
  }
  ok &= ExpectEqual("platform patch metadata follows desktop rules",
      crossdesk::CheckPlatformAppUpdate("1.6.0-2",
          R"({"downloads":{"android-arm64":{"version":"1.6.0","patch":3}}})",
          "android-arm64") == "1.6.0-3", true);

  {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() /
        ("crossdesk-linux-platform-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root);
    const auto write_marker = [&](const char* name, const std::string& value) {
      std::ofstream(root / name) << value << "\n";
    };
    const auto clear_markers = [&]() {
      std::error_code ignored;
      fs::remove(root / "package-name", ignored);
      fs::remove(root / "package-format", ignored);
    };
    const std::string version = "1.7.10-20261211";
    const auto fallback = std::string("https://github.com/kunkundi/crossdesk/releases");
    const auto latest = crossdesk::ParseVersionInfoJSON(
        R"({"version":"1.7.10-20261211","releaseDate":"2026-12-11","patch":0})");
    ok &= ExpectEqual("test release metadata parses", latest.has_value(), true);
    const nlohmann::json arch_manifest = nlohmann::json::parse(R"({"downloads":{
      "linux-amd64-arch":{"version":"1.7.10-20261211","releaseDate":"2026-12-11",
        "filename":"crossdesk-linux-amd64-v1.7.10-20261211.pkg.tar.zst",
        "url":"https://downloads.crossdesk.cn/crossdesk-linux-amd64-v1.7.10-20261211.pkg.tar.zst"},
      "linux-amd64-virtual-desktop-xfce-arch":{"version":"1.7.10-20261211","releaseDate":"2026-12-11",
        "filename":"crossdesk-virtual-desktop-xfce-linux-amd64-v1.7.10-20261211.pkg.tar.zst",
        "url":"https://downloads.crossdesk.cn/crossdesk-virtual-desktop-xfce-linux-amd64-v1.7.10-20261211.pkg.tar.zst"},
      "linux-amd64":{"version":"1.7.10-20261211","releaseDate":"2026-12-11",
        "filename":"crossdesk-linux-amd64-v1.7.10-20261211.deb",
        "url":"https://downloads.crossdesk.cn/crossdesk-linux-amd64-v1.7.10-20261211.deb"}}})");

    clear_markers();
    write_marker("package-name", "crossdesk");
    ok &= ExpectEqual("legacy DEB marker keeps platform key",
        crossdesk::updater::LinuxPlatformKey(root, "amd64") == "linux-amd64", true);
    ok &= ExpectEqual("DEB filename",
        crossdesk::updater::PackageFilename("linux-amd64", version) ==
            "crossdesk-linux-amd64-v1.7.10-20261211.deb", true);
    if (latest) {
      ok &= ExpectEqual("DEB download URL",
          crossdesk::LinuxUpdateDownloadUrl(arch_manifest, *latest, "amd64", root) ==
              "https://downloads.crossdesk.cn/crossdesk-linux-amd64-v1.7.10-20261211.deb", true);
    }

    write_marker("package-format", "arch");
    ok &= ExpectEqual("Arch package key",
        crossdesk::updater::LinuxPlatformKey(root, "amd64") == "linux-amd64-arch", true);
    ok &= ExpectEqual("Arch package filename",
        crossdesk::updater::PackageFilename("linux-amd64-arch", version) ==
            "crossdesk-linux-amd64-v1.7.10-20261211.pkg.tar.zst", true);
    ok &= ExpectEqual("Arch arm64 package filename",
        crossdesk::updater::PackageFilename("linux-arm64-arch", version) ==
            "crossdesk-linux-arm64-v1.7.10-20261211.pkg.tar.zst", true);
    if (latest) {
      ok &= ExpectEqual("Arch download URL",
          crossdesk::LinuxUpdateDownloadUrl(arch_manifest, *latest, "amd64", root) ==
              "https://downloads.crossdesk.cn/crossdesk-linux-amd64-v1.7.10-20261211.pkg.tar.zst", true);
      clear_markers();
      write_marker("package-name", "crossdesk");
      write_marker("package-format", "rpm");
      ok &= ExpectEqual("unknown package format has no platform key",
          crossdesk::updater::LinuxPlatformKey(root, "amd64").empty(), true);
      ok &= ExpectEqual("unknown package format opens release list",
          crossdesk::LinuxUpdateDownloadUrl(arch_manifest, *latest, "amd64", root) == fallback, true);
    }

    clear_markers();
    write_marker("package-name", "crossdesk-virtual-desktop-xfce");
    write_marker("package-format", "arch");
    ok &= ExpectEqual("Arch virtual desktop key",
        crossdesk::updater::LinuxPlatformKey(root, "amd64") ==
            "linux-amd64-virtual-desktop-xfce-arch", true);
    ok &= ExpectEqual("Arch virtual desktop filename",
        crossdesk::updater::PackageFilename("linux-amd64-virtual-desktop-xfce-arch", version) ==
            "crossdesk-virtual-desktop-xfce-linux-amd64-v1.7.10-20261211.pkg.tar.zst", true);
    if (latest) {
      ok &= ExpectEqual("Arch virtual desktop download URL",
          crossdesk::LinuxUpdateDownloadUrl(arch_manifest, *latest, "amd64", root) ==
              "https://downloads.crossdesk.cn/crossdesk-virtual-desktop-xfce-linux-amd64-v1.7.10-20261211.pkg.tar.zst", true);
    }
    clear_markers();
    write_marker("package-name", "crossdesk");
    ok &= ExpectEqual("DEB virtual desktop filename",
        crossdesk::updater::PackageFilename("linux-amd64-virtual-desktop-xfce", version) ==
            "crossdesk-virtual-desktop-xfce-linux-amd64-v1.7.10-20261211.deb", true);
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }

  return ok ? 0 : 1;
}
