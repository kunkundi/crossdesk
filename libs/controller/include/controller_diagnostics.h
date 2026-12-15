/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-30
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CONTROLLER_DIAGNOSTICS_H_
#define _CONTROLLER_DIAGNOSTICS_H_

#include <string>

namespace crossdesk {
// Returns a stable failure reason, or nullptr when the log is ready.
const char *InitializeControllerDiagnostics(const std::string &directory);
void WriteControllerDiagnostic(const std::string &message) noexcept;
}

#endif
