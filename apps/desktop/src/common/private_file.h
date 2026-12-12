/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-01
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PRIVATE_FILE_H_
#define _PRIVATE_FILE_H_

#include <filesystem>
#include <string>

namespace crossdesk::private_file {
// User-only files, atomic replacement, and rejection of shared/linked stores.
void EnsureDirectory(const std::filesystem::path& directory,
                     bool protect_existing = false);
std::string Read(const std::filesystem::path& path, bool repair_legacy_owner = true);
// Bounded, handle-checked legacy input; never repairs ownership or permissions.
std::string ReadLegacy(const std::filesystem::path& path);
void Write(const std::filesystem::path& path, const std::string& text);
#ifdef _WIN32
// Atomically replace a private file and return the Win32 status, including
// sharing violations that MoveFileEx reports as access denied.
unsigned long ReplaceTemporaryFile(const std::filesystem::path& temporary,
                                   const std::filesystem::path& target,
                                   bool write_through = true);
#endif
}

#endif
