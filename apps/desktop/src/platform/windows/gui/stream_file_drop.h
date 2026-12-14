/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-13
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _STREAM_FILE_DROP_H_
#define _STREAM_FILE_DROP_H_

#include <windows.h>

#include <functional>
#include <string>
#include <vector>

namespace crossdesk {

using WindowsFileDrop = std::function<void(POINT, std::vector<std::string>)>;
void ConfigureWindowsFileDrop(HWND window, const WindowsFileDrop& drop);
bool ConfirmWindowsFileDrop(HWND window, const std::string& prompt,
                            const std::vector<std::string>& paths);

}  // namespace crossdesk

#endif
