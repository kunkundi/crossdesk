/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-26
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _FOLDER_DIALOG_H_
#define _FOLDER_DIALOG_H_

#include <windows.h>

#include <stop_token>
#include <string>

namespace crossdesk {

enum class WindowsPathKind { receive_folder, diagnostic_zip };

// Run on a dedicated STA thread. An empty path means the user cancelled.
std::string ChooseWindowsPath(HWND owner, WindowsPathKind kind,
                              const std::string& title, const std::string& initial,
                              std::stop_token stop);

}  // namespace crossdesk

#endif
