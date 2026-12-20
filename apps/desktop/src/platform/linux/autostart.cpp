#include "platform/autostart_backend.h"

#include <limits.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace crossdesk::platform {
namespace {

constexpr const char* kInstalledExecutable = "/usr/lib/crossdesk/crossdesk-bin";
constexpr const char* kInstalledLauncher = "/usr/bin/crossdesk";
constexpr const char* kLoginSetup = "/usr/lib/crossdesk/crossdesk-x11-autostart";
constexpr const char* kLoginOwner =
    "/etc/systemd/system/crossdesk-x11-profile@.service.d/owner.conf";

std::string LoginCommand(const std::string& executable) {
  std::string command = "Exec=\"";
  for (char c : executable) {
    // Desktop files unescape string values before parsing quoted Exec arguments.
    switch (c) {
      case '\\': command += "\\\\\\\\"; break;
      case '"': case '$': case '`': command += "\\\\"; command += c; break;
      case '%': command += "%%"; break;
      case '\n': command += "\\n"; break;
      case '\r': command += "\\r"; break;
      case '\t': command += "\\t"; break;
      default: command += c;
    }
  }
  return command + "\" --autostart";
}

std::filesystem::path AutostartPath(const std::string& app_name) {
  const char* config = std::getenv("XDG_CONFIG_HOME");
  if (config && *config) return std::filesystem::path(config) / "autostart" / (app_name + ".desktop");
  const char* home = std::getenv("HOME");
  if (!home || !home[0]) return {};
  return std::filesystem::path(home) / ".config" / "autostart" /
         (app_name + ".desktop");
}

bool WriteDesktopEntry(const std::filesystem::path& path,
                       const std::string& contents) {
  // In particular, a failed migration must leave the previous entry intact.
  std::string temporary = path.string() + ".XXXXXX";
  const int fd = mkstemp(temporary.data());
  if (fd < 0) return false;
  std::FILE* file = fdopen(fd, "w");
  if (!file) {
    close(fd);
    std::remove(temporary.c_str());
    return false;
  }
  const bool written =
      std::fwrite(contents.data(), 1, contents.size(), file) == contents.size();
  const bool closed = std::fclose(file) == 0;
  if (written && closed && std::rename(temporary.c_str(), path.c_str()) == 0)
    return true;
  std::remove(temporary.c_str());
  return false;
}

}  // namespace

std::string GetAutostartExecutablePath() {
  char path[PATH_MAX] = {};
  const ssize_t count = readlink("/proc/self/exe", path, sizeof(path) - 1);
  if (count <= 0 || count >= static_cast<ssize_t>(sizeof(path) - 1)) return {};
  const std::string executable(path, static_cast<size_t>(count));
  // The deb launcher sets LD_LIBRARY_PATH for the private Slint runtime.
  // /proc/self/exe resolves to its exec() target and loses that setup.
  if (executable == kInstalledExecutable && access(kInstalledLauncher, X_OK) == 0)
    return kInstalledLauncher;
  return executable;
}

bool EnableAutostart(const std::string& app_name,
                     const std::string& executable_path) {
  const std::filesystem::path path = AutostartPath(app_name);
  if (path.empty()) return false;

  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);
  if (error) return false;

  return WriteDesktopEntry(path,
      "[Desktop Entry]\n"
      "Type=Application\n" + LoginCommand(executable_path) + "\n"
      "Hidden=false\n"
      "NoDisplay=false\n"
      "X-GNOME-Autostart-enabled=true\n"
      "Terminal=false\n"
      "StartupNotify=false\n"
      "Name=" + app_name + "\n");
}

bool MigrateLegacyAutostart(const std::string& app_name) {
  const auto launcher = GetAutostartExecutablePath();
  if (launcher.empty()) return false;
  const std::filesystem::path path = AutostartPath(app_name);
  if (path.empty()) return false;
  std::error_code error;
  const bool exists = std::filesystem::exists(path, error);
  if (error) return false;
  if (!exists) return true;
  if (!std::filesystem::is_regular_file(path, error) || error) return false;

  std::ifstream file(path);
  if (!file.is_open()) return false;
  std::string contents((std::istreambuf_iterator<char>(file)), {});
  if (file.bad()) return false;
  file.close();

  bool desktop_entry = false;
  for (size_t start = 0; start < contents.size();) {
    const size_t newline = contents.find('\n', start);
    const size_t end = newline == std::string::npos ? contents.size() : newline;
    size_t line_end = end;
    if (line_end > start && contents[line_end - 1] == '\r') --line_end;
    const std::string line = contents.substr(start, line_end - start);
    if (!line.empty() && line.front() == '[')
      desktop_entry = line == "[Desktop Entry]";
    if (desktop_entry && line.rfind("Exec=", 0) == 0) {
      const std::string command = "Exec=" + launcher;
      const std::string marked = LoginCommand(launcher);
      if (line == marked) return true;
      if (line == command ||
          (launcher == kInstalledLauncher && line == std::string("Exec=") + kInstalledExecutable)) {
        // Preserve Hidden, desktop restrictions and all other user settings.
        contents.replace(start, line_end - start, marked);
        return WriteDesktopEntry(path, contents);
      }
    }
    start = end == contents.size() ? end : end + 1;
  }
  return true;  // Leave custom commands and other installations alone.
}

bool DisableAutostart(const std::string& app_name) {
  const std::filesystem::path path = AutostartPath(app_name);
  if (path.empty()) return false;
  std::error_code error;
  return std::filesystem::remove(path, error) && !error;
}

bool IsAutostartEnabled(const std::string& app_name) {
  const std::filesystem::path path = AutostartPath(app_name);
  return !path.empty() && std::filesystem::is_regular_file(path);
}

bool InstalledLoginAutostart() {
  if (GetAutostartExecutablePath() != kInstalledLauncher) return false;
  std::ifstream file(AutostartPath("CrossDesk"));
  bool section = false, found = false;
  for (std::string line; std::getline(file, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!line.empty() && line.front() == '[') section = line == "[Desktop Entry]";
    if (!section) continue;
    if (line == "Hidden=true" || line == "X-GNOME-Autostart-enabled=false") return false;
    if (line.rfind("Exec=", 0) == 0) {
      if (found || line != LoginCommand(kInstalledLauncher)) return false;
      found = true;
    }
  }
  return found && !file.bad();
}

bool SupportsX11LoginAutostart() {
  if (GetAutostartExecutablePath() != kInstalledLauncher || access(kLoginSetup, X_OK) ||
      access("/run/systemd/system", F_OK) || !getuid()) return false;
  if (access(kLoginOwner, F_OK) == 0) {
    // A second account can still manage its own desktop autostart.
    std::ifstream owner(kLoginOwner);
    std::string section, line;
    return std::getline(owner, section) && std::getline(owner, line) &&
           line == "User=" + std::to_string(getuid());
  }
  // A system unit can resolve the installed account's standard XDG paths,
  // but cannot inherit custom paths from an interactive shell.
  const char* home = std::getenv("HOME");
  if (!home || !*home) return false;
  const char* config = std::getenv("XDG_CONFIG_HOME");
  const char* cache = std::getenv("XDG_CACHE_HOME");
  if ((config && *config && config != std::filesystem::path(home) / ".config") ||
      (cache && *cache && cache != std::filesystem::path(home) / ".cache")) return false;
  std::error_code error;
  auto dm = std::filesystem::read_symlink("/etc/systemd/system/display-manager.service", error);
  if (error) {
    std::string name;
    std::ifstream input("/etc/X11/default-display-manager");
    if (!std::getline(input, name)) return false;
    dm = name;
  }
  const auto name = dm.stem();
  return name == "lightdm" || name == "gdm" || name == "gdm3" || name == "sddm";
}

bool SetX11LoginAutostart(bool enabled) {
  if (!SupportsX11LoginAutostart()) return true;
  if (!enabled && access(kLoginOwner, F_OK) != 0) return true;
  // Authorize only the fixed, installed system helper. Credentials never
  // appear in the command line or in the administrator's environment.
  const char* args[] = {"/usr/bin/pkexec", kLoginSetup, enabled ? "enable" : "disable", nullptr};
  pid_t pid;
  if (posix_spawn(&pid, args[0], nullptr, nullptr, const_cast<char**>(args), environ) != 0)
    return false;
  int status;
  while (waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) return false;
  }
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

}  // namespace crossdesk::platform
