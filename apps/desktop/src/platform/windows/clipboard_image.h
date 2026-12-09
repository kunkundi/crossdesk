/*
 * @Author: DI JUNKUN
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOWS_CLIPBOARD_IMAGE_H_
#define _WINDOWS_CLIPBOARD_IMAGE_H_

#include <windows.h>

#include <filesystem>

namespace crossdesk {

// Render a validated PNG file as the requested native Windows clipboard format
// (32-bit bottom-up CF_DIB when |dib| is true, or raw PNG bytes otherwise).
HRESULT RenderClipboardScreenshot(const std::filesystem::path& path, bool dib,
                                  HGLOBAL* result);

}  // namespace crossdesk

#endif  // _WINDOWS_CLIPBOARD_IMAGE_H_
