/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _STREAM_TITLEBAR_H_
#define _STREAM_TITLEBAR_H_

#include <slint.h>

namespace crossdesk {

enum class WindowsStreamMove { Idle, Active, Moved, Resized };

template <typename Window>
WindowsStreamMove PollWindowsStreamMove(const slint::ComponentHandle<Window>& stream,
                                        bool consume_finished = true);

template <typename Window>
void InitializeWindowsStreamTitlebar(const slint::ComponentHandle<Window>& stream);

template <typename Window>
void ConfigureWindowsNativeTitlebar(const slint::ComponentHandle<Window>& window);

template <typename Window>
bool ConfigureWindowsStreamTitlebar(const slint::ComponentHandle<Window>& stream);

}  // namespace crossdesk

#endif
