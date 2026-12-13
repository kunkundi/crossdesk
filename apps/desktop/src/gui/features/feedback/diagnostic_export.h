/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DIAGNOSTIC_EXPORT_H_
#define _DIAGNOSTIC_EXPORT_H_

#include <ctime>
#include <filesystem>
#include <optional>
#include <string>

namespace crossdesk::feedback {

enum class ExportError { none, no_logs, read_failed, write_failed };
struct ExportResult {
  ExportError error = ExportError::none;
};

struct DiagnosticLogDirectories {
  std::filesystem::path application;
  std::filesystem::path transport;
  // An engaged but empty path means the managed host is unavailable.
  std::optional<std::filesystem::path> host;
  std::filesystem::path host_components;
  std::filesystem::path user_profile;
  bool using_last_host_directories = false;
};

ExportResult ExportDiagnostics(const DiagnosticLogDirectories& directories,
                               const std::filesystem::path& destination,
                               const std::string& version,
                               std::time_t now = std::time(nullptr));
std::string DiagnosticFileName();

}  // namespace crossdesk::feedback

#endif
