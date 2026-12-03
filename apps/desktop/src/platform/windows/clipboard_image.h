#pragma once

#include <windows.h>
#include <filesystem>

namespace crossdesk {

// Render a validated PNG file as the requested native clipboard format.
HRESULT RenderClipboardScreenshot(const std::filesystem::path& path, bool dib,
                                  HGLOBAL* result);

}  // namespace crossdesk
