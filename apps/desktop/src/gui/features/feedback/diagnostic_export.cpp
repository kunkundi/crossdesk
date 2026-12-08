#include "diagnostic_export.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "common/private_file.h"
#include "build_identity.h"

namespace crossdesk::feedback {
namespace {
namespace fs = std::filesystem;
constexpr size_t kMiB = 1024 * 1024;
constexpr size_t kLogBudget = 24 * kMiB;

std::string TimeText(std::time_t value, const char* format, bool utc = false) {
  std::tm time{};
#ifdef _WIN32
  if (utc)
    gmtime_s(&time, &value);
  else
    localtime_s(&time, &value);
#else
  if (utc)
    gmtime_r(&value, &time);
  else
    localtime_r(&value, &time);
#endif
  std::ostringstream out;
  out << std::put_time(&time, format);
  return out.str();
}

struct Entry {
  std::string name, text;
  uint32_t crc = 0, offset = 0;
};

void Put(std::string& out, uint32_t value, int bytes) {
  for (int i = 0; i < bytes; ++i) out += static_cast<char>(value >> (i * 8));
}
uint32_t Crc32(std::string_view text) {
  static const auto table = [] {
    std::array<uint32_t, 256> values{};
    for (uint32_t i = 0; i < values.size(); ++i) {
      uint32_t value = i;
      for (int bit = 0; bit < 8; ++bit)
        value = (value >> 1) ^ ((value & 1) ? 0xedb88320u : 0u);
      values[i] = value;
    }
    return values;
  }();
  uint32_t crc = 0xffffffffu;
  for (unsigned char byte : text) crc = table[(crc ^ byte) & 255] ^ (crc >> 8);
  return crc ^ 0xffffffffu;
}

// A bounded, stored ZIP needs neither ZIP64 nor an external archiver. Fixed
// ASCII entry names prevent exported paths from disclosing local directories.
std::string Zip(std::vector<Entry>& entries) {
  std::string out;
  size_t size_hint = 22;  // End record, plus the local and central file headers.
  for (const auto& entry : entries)
    size_hint += 30 + 46 + 2 * entry.name.size() + entry.text.size();
  out.reserve(size_hint);
  for (auto& entry : entries) {
    entry.offset = static_cast<uint32_t>(out.size());
    entry.crc = Crc32(entry.text);
    Put(out, 0x04034b50, 4);
    Put(out, 20, 2);
    Put(out, 0, 2);
    Put(out, 0, 2);
    Put(out, 0, 2);
    Put(out, 33, 2);
    Put(out, entry.crc, 4);
    Put(out, entry.text.size(), 4);
    Put(out, entry.text.size(), 4);
    Put(out, entry.name.size(), 2);
    Put(out, 0, 2);
    out += entry.name;
    out += entry.text;
  }
  const auto start = out.size();
  for (const auto& entry : entries) {
    Put(out, 0x02014b50, 4);
    Put(out, 20, 2);
    Put(out, 20, 2);
    Put(out, 0, 2);
    Put(out, 0, 2);
    Put(out, 0, 2);
    Put(out, 33, 2);
    Put(out, entry.crc, 4);
    Put(out, entry.text.size(), 4);
    Put(out, entry.text.size(), 4);
    Put(out, entry.name.size(), 2);
    Put(out, 0, 2);
    Put(out, 0, 2);
    Put(out, 0, 2);
    Put(out, 0, 2);
    Put(out, 0, 4);
    Put(out, entry.offset, 4);
    out += entry.name;
  }
  const auto size = out.size() - start;
  Put(out, 0x06054b50, 4);
  Put(out, 0, 2);
  Put(out, 0, 2);
  Put(out, entries.size(), 2);
  Put(out, entries.size(), 2);
  Put(out, size, 4);
  Put(out, start, 4);
  Put(out, 0, 2);
  return out;
}

std::string Platform() {
#if defined(_WIN32)
  return "Windows";
#elif defined(__APPLE__)
  return "macOS";
#elif defined(__OHOS__)
  return "HarmonyOS";
#else
  return "Linux";
#endif
}
struct LogFile {
  fs::path path;
  std::string name;
  size_t requested;
  unsigned weight;
};

bool SameDirectory(const fs::path& a, const fs::path& b) {
  std::error_code error;
  return a == b || fs::equivalent(a, b, error);
}

struct LogCollection {
  std::vector<LogFile> files;
  std::string coverage;
  bool read_failed = false;

  void ReadFailure(const std::string& name) {
    read_failed = true;
    coverage += name + ": could not read\n";
  }

  void AddFamily(const fs::path& root, const std::string& stem,
                 const std::string& prefix, size_t current_limit,
                 bool expected = false) {
    if (root.empty()) return;
    std::error_code error;
    auto directory = fs::symlink_status(root, error);
    const auto parent = (root / stem).parent_path();
    if (fs::is_directory(directory) && root != parent)
      directory = fs::symlink_status(parent, error);
    if (!fs::is_directory(directory)) {
      if (directory.type() != fs::file_type::not_found)
        ReadFailure(prefix + stem + ".log");
      else if (expected)
        coverage += prefix + stem + ".log: missing\n";
      return;
    }
    // CrossDesk and MiniRTC rotate name.log to name.1.log through name.3.log.
    for (unsigned rotation = 0; rotation <= 3; ++rotation) {
      const auto suffix = rotation ? "." + std::to_string(rotation) + ".log" : ".log";
      const auto name = prefix + stem + suffix;
      const auto path = root / (stem + suffix);
      const auto status = fs::symlink_status(path, error);
      if (status.type() == fs::file_type::not_found) {
        if (expected && !rotation) coverage += name + ": missing\n";
        continue;
      }
      if (error || !fs::is_regular_file(status)) {
        ReadFailure(name);
        continue;
      }
      const auto size = fs::file_size(path, error);
      if (error) {
        ReadFailure(name);
      } else if (size) {
        const auto limit = rotation ? std::min(current_limit, 5 * kMiB) : current_limit;
        files.push_back({path, name, static_cast<size_t>(std::min<uintmax_t>(size, limit)),
                         rotation == 0 ? 4u : rotation == 1 ? 2u : 1u});
      } else {
        coverage += name + ": empty\n";
      }
    }
  }

  void AddComponents(const fs::path& root, const std::string& prefix, size_t limit) {
    for (const auto stem : {"crossdesk-wgc", "crossdesk-display-guard",
             "crossdesk-autostart-cli", "crossdesk-service-cli",
             "service/crossdesk", "session_helper/crossdesk"}) {
      AddFamily(root, stem, prefix, limit);
    }
  }
};

LogCollection FindLogs(const DiagnosticLogDirectories& dirs) {
  LogCollection logs;
  logs.AddFamily(dirs.application, "crossdesk", "", 8 * kMiB, true);
  logs.AddFamily(dirs.transport, "minirtc", "", 8 * kMiB, true);
  logs.AddComponents(dirs.application, "", 5 * kMiB);
  // A portable helper may fall back to its account profile when the
  // installation directory is read-only.
  if (!dirs.user_profile.empty() && !SameDirectory(dirs.user_profile, dirs.application))
    logs.AddFamily(dirs.user_profile, "session_helper/crossdesk", "profile/", 2 * kMiB);

  if (!dirs.host) return logs;
  if (dirs.host->empty()) {
    logs.coverage += "Persistent host: offline or log directory unavailable.\n";
    return logs;
  }
  if (dirs.using_last_host_directories)
    logs.coverage += "Persistent host: using the last reported log directories.\n";
  logs.AddFamily(*dirs.host, "crossdesk", "host/", 2 * kMiB, true);
  logs.AddFamily(*dirs.host, "minirtc", "host/", 2 * kMiB, true);
  // Older hosts advertise only the unattended directory in their account profile.
  const auto profile = dirs.host->filename() == "unattended" ? dirs.host->parent_path() : fs::path{};
  const auto& components = dirs.host_components.empty() ? profile : dirs.host_components;
  if (!components.empty()) {
    if (SameDirectory(components, dirs.application))
      logs.coverage += "Host components share the application log directory.\n";
    else
      logs.AddComponents(components, "host/", 2 * kMiB);
  }
  if (!profile.empty() && !SameDirectory(profile, components) &&
      !SameDirectory(profile, dirs.application) && !SameDirectory(profile, dirs.user_profile))
    logs.AddFamily(profile, "session_helper/crossdesk", "host/profile/", 2 * kMiB);
  return logs;
}

std::string TimeRange(std::string_view data) {
  std::string_view first, last;
  for (size_t pos = 0; pos < data.size();) {
    // Both loggers prefix records with [YYYY-MM-DD HH:MM:SS.mmm].
    if (data.size() - pos >= 25 && data[pos] == '[' && data[pos + 5] == '-' &&
        data[pos + 11] == ' ' && data[pos + 24] == ']') {
      last = data.substr(pos + 1, 23);
      if (first.empty()) first = last;
    }
    const auto end = data.find('\n', pos);
    if (end == data.npos) break;
    pos = end + 1;
  }
  return first.empty() ? "timestamps unavailable" : std::string(first) + " to " + std::string(last);
}

bool ReadTail(const fs::path& path, size_t limit, std::string& data, bool& tail) {
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  const auto end = input.tellg();
  if (end < 0) return false;
  const auto size = static_cast<uint64_t>(end);
  const auto count = static_cast<size_t>(std::min<uint64_t>(size, limit));
  const auto offset = static_cast<std::streamoff>(size - count);
  tail = offset > 0;
  input.seekg(tail ? offset - 1 : 0);
  const bool partial_line = tail && input.get() != '\n';
  data.resize(count);
  if (!input.read(data.data(), static_cast<std::streamsize>(count))) return false;
  if (partial_line) {
    const auto newline = data.find('\n');
    if (newline != data.npos && newline + 1 < count) data.erase(0, newline + 1);
  }
  return true;
}

// Satisfy small files first, then share the remaining bytes among large files.
// Current and recently rotated logs get more space while every source gets a tail.
void CollectLogs(LogCollection& logs, std::vector<Entry>& entries) {
  std::stable_sort(logs.files.begin(), logs.files.end(), [](const LogFile& a, const LogFile& b) {
    return a.requested * b.weight < b.requested * a.weight;
  });
  unsigned weight = 0;
  for (const auto& file : logs.files) weight += file.weight;
  size_t remaining = kLogBudget;
  for (const auto& file : logs.files) {
    const size_t limit = std::min(file.requested, remaining * file.weight / weight);
    weight -= file.weight;
    bool tail = false;
    std::string data;
    if (!ReadTail(file.path, limit, data, tail)) {
      logs.ReadFailure(file.name);
    } else if (data.empty()) {
      logs.coverage += file.name + ": empty\n";
    } else {
      remaining -= data.size();
      logs.coverage += file.name + (tail ? " (tail): " : ": ") + TimeRange(data) + "\n";
      entries.push_back({file.name, std::move(data)});
    }
  }
}
}  // namespace

std::string DiagnosticFileName() {
  return "CrossDesk-diagnostics-" +
         TimeText(std::time(nullptr), "%Y%m%d-%H%M%S") + ".zip";
}

ExportResult ExportDiagnostics(const DiagnosticLogDirectories& directories,
                               const fs::path& destination,
                               const std::string& version, std::time_t now) {
  std::vector<Entry> entries;
  LogCollection logs;
  try {
    logs = FindLogs(directories);
    CollectLogs(logs, entries);
  } catch (...) {
    return {ExportError::read_failed};
  }
  if (entries.empty()) return {logs.read_failed ? ExportError::read_failed : ExportError::no_logs};
  const auto& identity = GetBuildIdentity();
  std::string info =
      "CrossDesk diagnostics\nVersion: " + version +
      "\nCrossDesk commit: " + identity.crossdesk_revision +
      "\nCrossDesk source state: " + identity.crossdesk_state +
      "\nMiniRTC commit: " + identity.minirtc_revision +
      "\nMiniRTC source state: " + identity.minirtc_state +
      "\nPlatform: " + Platform() +
      "\nProcess bits: " + std::to_string(sizeof(void*) * 8) +
      "\nExported UTC: " + TimeText(now, "%Y-%m-%d %H:%M:%S", true) +
      "\n" + logs.coverage +
      "Included log contents are unredacted.\n"
      "Configuration files and screen previews are not included.\n"
      "Review the logs before sharing. GitHub issue attachments are public.\n";
  entries.insert(entries.begin(), {"environment.txt", std::move(info)});
  try {
    private_file::Write(destination, Zip(entries));
  } catch (...) {
    return {ExportError::write_failed};
  }
  return {};
}
}  // namespace crossdesk::feedback
