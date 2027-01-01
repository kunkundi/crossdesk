#include "updater/update_platform.h"

#include <unistd.h>
#include <sys/stat.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace crossdesk::updater {
namespace {
bool ArchInstallation(const fs::path& application) {
  std::ifstream marker(application.parent_path() / "package-format");
  std::string format;
  return std::getline(marker, format) && format == "arch";
}

std::string TrimLine(std::string value) {
  while (!value.empty() && (value.back() == '\n' || value.back() == '\r')) value.pop_back();
  return value;
}

bool Digits(const std::string& value) {
  return !value.empty() && value.find_first_not_of("0123456789") == std::string::npos;
}

std::string PacmanVersion(const std::string& version) {
  std::string result = version;
  if (!result.empty() && result.front() == 'v') result.erase(0, 1);
  // Arch pkgver cannot contain '-' and CrossDesk Arch packages use pkgrel 1.
  // package_arch.sh encodes base.patch.date, padding a missing patch with 0 so
  // patch releases sort after the base release regardless of build date.
  const auto first = result.find('-');
  const auto second = first == std::string::npos ? std::string::npos : result.find('-', first + 1);
  if (first != std::string::npos && second == std::string::npos) {
    const auto date = result.substr(first + 1);
    if (Digits(date) && date.size() == 8)
      return result.substr(0, first) + ".0." + date + "-1";
  } else if (first != std::string::npos && second != std::string::npos &&
             result.find('-', second + 1) == std::string::npos) {
    const auto middle = result.substr(first + 1, second - first - 1);
    const auto last = result.substr(second + 1);
    if (Digits(middle) && Digits(last) && last.size() == 8)
      return result.substr(0, first) + "." + middle + "." + last + "-1";  // base-patch-date
    if (Digits(middle) && Digits(last) && middle.size() == 8)
      return result.substr(0, first) + "." + last + "." + middle + "-1";  // base-date-patch
  }
  return result + "-1";
}

bool VerifiedDebianInstallation(const fs::path& application, const std::string& name,
                                const std::string& version) {
  std::string status;
  const char* format = "--showformat=${db:Status-Status} ${db:Status-Eflag} ${Version}";
  if (Run("/usr/bin/dpkg-query", {"--show", format, name}, &status) != 0 ||
      status != "installed ok " + version) return false;

  // dpkg --verify reports differences on stdout even when it returns zero.
  // Require checksum coverage, including the exact private Slint runtime,
  // since older dpkg versions can skip missing files.
  std::string sums, differences;
  if (Run("/usr/bin/dpkg-query", {"--control-show", name, "md5sums"}, &sums) != 0 ||
      Run("/usr/bin/dpkg", {"--verify", name}, &differences) != 0 || !differences.empty())
    return false;
  for (const auto& path : {fs::path("/usr/bin/crossdesk"), application, HelperPath(application)}) {
    if (sums.find("  " + path.relative_path().string() + "\n") == std::string::npos ||
        !InstalledExecutable(path)) return false;
  }
  std::istringstream files(sums);
  std::string checksum, relative;
  while (files >> checksum >> relative) {
    if (relative.rfind("usr/lib/crossdesk/libslint_cpp", 0) != 0) continue;
    const auto library = fs::path("/") / relative;
    const auto info = fs::symlink_status(library);
    return library.parent_path() == application.parent_path() && fs::is_regular_file(info) &&
           (info.permissions() & fs::perms::others_read) != fs::perms::none &&
           fs::file_size(library) > 0;
  }
  return false;
}

bool VerifiedArchInstallation(const fs::path& application, const std::string& name,
                              const std::string& version) {
  std::string installed;
  if (Run("/usr/bin/pacman", {"-Q", name}, &installed) != 0 ||
      TrimLine(installed) != name + " " + PacmanVersion(version)) return false;
  // pacman -Qkk returns non-zero when a packaged file is missing or modified.
  if (Run("/usr/bin/pacman", {"-Qkk", name}) != 0) return false;
  for (const auto& path : {fs::path("/usr/bin/crossdesk"), application, HelperPath(application)}) {
    if (!InstalledExecutable(path)) return false;
  }
  // The private Slint runtime is part of the package and must stay beside the executable.
  bool slint = false;
  std::error_code error;
  for (const auto& entry : fs::directory_iterator(application.parent_path(), error)) {
    if (entry.path().filename().string().rfind("libslint_cpp", 0) != 0) continue;
    const auto info = entry.symlink_status(error);
    const auto size = fs::file_size(entry.path(), error);
    if (error || !fs::is_regular_file(info) ||
        (info.permissions() & fs::perms::others_read) == fs::perms::none || size == 0)
      return false;
    slint = true;
  }
  return !error && slint;
}

bool VerifiedInstallation(const fs::path& application, const std::string& name,
                          const std::string& version) {
  return ArchInstallation(application)
      ? VerifiedArchInstallation(application, name, version)
      : VerifiedDebianInstallation(application, name, version);
}

std::vector<std::string> HeadlessArguments(const std::vector<std::string>& arguments) {
  std::vector<std::string> result;
  for (std::size_t i = 0; i < arguments.size(); ++i) {
    const auto& argument = arguments[i];
    if (argument == "--headless" || argument == "--no-headless") {
      result.push_back(argument);
    } else if (argument == "--headless-display" || argument == "--headless-size" ||
               argument == "--headless-session") {
      if (i + 1 == arguments.size() || arguments[i + 1].empty() ||
          arguments[i + 1].rfind("--", 0) == 0)
        throw std::runtime_error("Missing headless restart argument");
      result.push_back(argument);
      result.push_back(arguments[++i]);
    }
    // Internal modes such as --child must never replace a normal restart.
  }
  return result;
}
}  // namespace

fs::path ExecutablePath() { return fs::read_symlink("/proc/self/exe"); }
bool SupportedInstallation(const fs::path& application) {
  return application == fs::path("/usr/lib/crossdesk/crossdesk-bin") &&
         !PlatformKey(application).empty() && fs::is_regular_file(HelperPath(application)) &&
         access("/usr/bin/pkexec", X_OK) == 0 &&
         access(ArchInstallation(application) ? "/usr/bin/pacman" : "/usr/bin/apt-get",
                X_OK) == 0;
}
int RunElevated(const fs::path& executable, const fs::path& job) {
  return Run("/usr/bin/pkexec", {executable.string(), "--install", job.string()});
}
void WaitForApplicationExit(const fs::path& application) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(45);
  do {
    bool running = false;
    for (const auto& entry : fs::directory_iterator("/proc")) {
      const auto name = entry.path().filename().string();
      if (name.empty() || name.find_first_not_of("0123456789") != std::string::npos) continue;
      std::error_code error;
      const auto executable = fs::read_symlink(entry.path() / "exe", error);
      if (!error && executable == application) running = true;
      // Fail closed when a matching process cannot be inspected. A disappeared
      // process has no comm file and does not block installation.
      if (error) {
        std::ifstream comm(entry.path() / "comm");
        std::string process_name;
        std::getline(comm, process_name);
        if (process_name == "crossdesk-bin") running = true;
      }
    }
    if (!running) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  } while (std::chrono::steady_clock::now() < deadline);
  throw std::runtime_error("CrossDesk is still running; stop other sessions or its supervisor and retry");
}
InstallResult InstallPackage(const fs::path& package, const fs::path& application,
                             const Artifact& artifact) {
  if (PlatformKey(application) != artifact.platform) return InstallResult::kRepairRequired;
  const auto name = artifact.platform.find("-virtual-desktop-xfce") != std::string::npos
      ? "crossdesk-virtual-desktop-xfce" : "crossdesk";
  int code;
  if (ArchInstallation(application)) {
    // No shell and no automatic dependency removal. pacman owns the package
    // database lock; a busy database, an unsigned package rejected by local
    // signature policy, or a dependency error is reported as failure.
    code = Run("/usr/bin/pacman",
               {"-U", "--noconfirm", "--noprogressbar", package.string()});
  } else {
    // No shell and no automatic dependency removal. apt owns dpkg locking and
    // dependency resolution; a busy/broken package manager is reported as failure.
    setenv("DEBIAN_FRONTEND", "noninteractive", 1);
    code = Run("/usr/bin/apt-get", {"install", "--yes", "--no-remove",
                           "-o", "Dpkg::Options::=--force-confold", package.string()});
  }
  if (PlatformKey(application) != artifact.platform) return InstallResult::kRepairRequired;
  if (VerifiedInstallation(application, name, artifact.version))
    return code == 0 ? InstallResult::kInstalled : InstallResult::kVerifiedAfterFailure;
  auto previous = BuildVersion();
  if (!previous.empty() && previous.front() == 'v') previous.erase(0, 1);
  return VerifiedInstallation(application, name, previous)
      ? InstallResult::kVerifiedAfterFailure : InstallResult::kRepairRequired;
}
void NotifyRepairRequired(const std::string& message) {
  if (access("/usr/bin/zenity", X_OK) == 0)
    Launch("/usr/bin/zenity", {"--error", "--title=CrossDesk", "--text", message});
  else if (access("/usr/bin/notify-send", X_OK) == 0)
    Launch("/usr/bin/notify-send", {"--urgency=critical", "CrossDesk", message});
}
std::vector<std::string> RestartArguments() {
  // The built-in headless supervisor forks the GUI without exec, so procfs
  // still contains its original display/session options in the GUI process.
  std::istringstream command_line(ReadText("/proc/self/cmdline", 32768));
  std::string argument;
  std::getline(command_line, argument, '\0');  // Executable name.
  std::vector<std::string> arguments;
  while (std::getline(command_line, argument, '\0')) arguments.push_back(argument);
  return HeadlessArguments(arguments);
}
void Restart(const fs::path&, const std::vector<std::string>& arguments) {
  Launch("/usr/bin/crossdesk", HeadlessArguments(arguments));
}
}  // namespace crossdesk::updater
