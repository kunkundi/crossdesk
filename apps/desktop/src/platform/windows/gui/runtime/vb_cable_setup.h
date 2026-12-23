/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _VB_CABLE_SETUP_H_
#define _VB_CABLE_SETUP_H_

namespace crossdesk {

enum class VbCableSetup { idle, installing, ready, check_device, restart_required, failed };

bool VbCableRestartPending();
// Retry a deferred install-time check in the interactive user's session.
void RecoverVbCableDefaults(bool recording);
// Installer entry point. Uses PnP without starting an SDL audio session.
unsigned long InstallVbCableDriver();
VbCableSetup PrepareVbCable();

}  // namespace crossdesk

#endif
