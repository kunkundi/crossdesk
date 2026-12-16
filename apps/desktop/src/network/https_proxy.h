/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _HTTPS_PROXY_H_
#define _HTTPS_PROXY_H_

#include <string>

namespace crossdesk {
struct HttpProxyRoute {
  std::string url, username, password;
  bool valid = true;
};
}  // namespace crossdesk
#endif
