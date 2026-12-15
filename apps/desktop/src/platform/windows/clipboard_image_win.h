/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-14
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CLIPBOARD_IMAGE_WIN_H_
#define _CLIPBOARD_IMAGE_WIN_H_

#include <windows.h>
#include <cstdint>
#include <vector>

namespace crossdesk {

HRESULT RenderClipboardImage(const std::vector<uint8_t>& png, bool dib, HGLOBAL* result);

}  // namespace crossdesk

#endif
