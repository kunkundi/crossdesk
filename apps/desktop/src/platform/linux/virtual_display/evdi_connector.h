/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-24
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _EVDI_CONNECTOR_H_
#define _EVDI_CONNECTOR_H_

#include "evdi_mode.h"

namespace crossdesk::evdi {

// The guard runs in its own process. It controls one hotplug connector, and
// Xorg owns modesetting. This boundary also allows exercising crash recovery
// on a disposable Xorg dummy output without loading a kernel module.
struct Connector {
  virtual ~Connector() = default;
  virtual bool Claim() = 0;
  virtual bool Connect(const Edid& edid) = 0;
  virtual const char* CheckHealth() = 0;
  virtual bool HasFrame(DisplayResolution size) const = 0;
  virtual void Disconnect() = 0;
  int index = -1;
};

int Serve(Connector& driver);

}  // namespace crossdesk::evdi

#endif
