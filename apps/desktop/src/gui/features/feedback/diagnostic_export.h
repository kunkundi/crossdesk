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

enum class ExportError { none, no_logs, read_failed, write_failed, too_large };
struct ExportResult {
  ExportError error = ExportError::none;
};

// GUI logs are copied in full. An attached host contributes bounded log tails.
// An empty host path records an unavailable host in the archive.
ExportResult ExportDiagnostics(const std::filesystem::path& application_logs,
                               const std::filesystem::path& transport_logs,
                               const std::filesystem::path& destination,
                               const std::string& version,
                               std::time_t now = std::time(nullptr),
                               std::optional<std::filesystem::path> host_logs =
                                   std::nullopt,
                               bool debug_logging_enabled = false);
std::string DiagnosticFileName();

}  // namespace crossdesk::feedback

#endif
