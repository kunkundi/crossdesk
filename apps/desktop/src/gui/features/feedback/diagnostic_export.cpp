#include "diagnostic_export.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string_view>
#include <utility>
#include <vector>

#include "common/private_file.h"
#include "build_identity.h"

namespace crossdesk::feedback {
namespace {
constexpr size_t kMaxSource = 8 * 1024 * 1024;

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
}  // namespace

std::string DiagnosticFileName() {
  return "CrossDesk-diagnostics-" +
         TimeText(std::time(nullptr), "%Y%m%d-%H%M%S") + ".zip";
}

ExportResult ExportDiagnostics(const std::filesystem::path& application_logs,
                               const std::filesystem::path& transport_logs,
                               const std::filesystem::path& destination,
                               const std::string& version, std::time_t now,
                               std::optional<std::filesystem::path> host_logs,
                               bool debug_logging_enabled) {
  std::vector<Entry> entries;
  std::string coverage;
  auto append = [&](const std::filesystem::path& path, const std::string& name,
                    bool host) -> ExportError {
    constexpr size_t kHostTailBytes = 2 * 1024 * 1024;
    std::error_code error;
    const auto status = std::filesystem::symlink_status(path, error);
    if (status.type() == std::filesystem::file_type::not_found)
      return ExportError::no_logs;
    if (error || !std::filesystem::is_regular_file(status))
      return ExportError::read_failed;
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input || input.tellg() < 0) return ExportError::read_failed;
    const auto size = static_cast<uint64_t>(input.tellg());
    if (!host && size > kMaxSource) return ExportError::too_large;
    const auto count = static_cast<size_t>(
        host ? std::min<uint64_t>(size, kHostTailBytes) : size);
    if (!count) return ExportError::no_logs;
    const auto offset = static_cast<std::streamoff>(size - count);
    input.seekg(offset > 0 ? offset - 1 : 0);
    const bool partial_line = offset > 0 && input.get() != '\n';
    std::string data(count, '\0');
    if (!input.read(data.data(), static_cast<std::streamsize>(count)))
      return ExportError::read_failed;
    if (partial_line) {
      // Drop the partial line at the beginning of a bounded host snapshot.
      const auto newline = data.find('\n');
      if (newline == data.npos || newline + 1 == count) return ExportError::no_logs;
      data.erase(0, newline + 1);
    }
    std::string first, last;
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
    coverage += name + (count < size ? " (tail): " : ": ") +
                (first.empty() ? "timestamps unavailable" : first + " to " + last) + "\n";
    entries.push_back({name, std::move(data)});
    return ExportError::none;
  };
  try {
    for (const auto& [directory, name] :
         {std::pair{application_logs, std::string("crossdesk.log")},
          std::pair{transport_logs, std::string("minirtc.log")}}) {
      const auto result = append(directory / name, name, false);
      if (result != ExportError::none && result != ExportError::no_logs) return {result};
    }
    if (host_logs && host_logs->empty())
      coverage += "Persistent host: offline or log directory unavailable.\n";
    if (host_logs && !host_logs->empty()) {
      for (const auto name : {"minirtc.log", "crossdesk.log"}) {
        const auto entry = std::string("host/") + name;
        const auto result = append(*host_logs / name, entry, true);
        if (result != ExportError::none)
          coverage += entry + (result == ExportError::no_logs ? ": missing or empty\n"
                                                              : ": could not read\n");
      }
    }
  } catch (...) {
    return {ExportError::read_failed};
  }
  if (entries.empty()) return {ExportError::no_logs};
  const auto& identity = GetBuildIdentity();
  std::string info =
      "CrossDesk diagnostics\nVersion: " + version +
      "\nCrossDesk commit: " + identity.crossdesk_revision +
      "\nCrossDesk source state: " + identity.crossdesk_state +
      "\nMiniRTC commit: " + identity.minirtc_revision +
      "\nMiniRTC source state: " + identity.minirtc_state +
      "\nPlatform: " + Platform() +
      "\nProcess bits: " + std::to_string(sizeof(void*) * 8) +
      "\nLog level: " + (debug_logging_enabled ? "debug" : "info") +
      "\nExported UTC: " + TimeText(now, "%Y-%m-%d %H:%M:%S", true) +
      "\n" + coverage +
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
