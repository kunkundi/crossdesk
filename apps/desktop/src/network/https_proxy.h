/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _HTTPS_PROXY_H_
#define _HTTPS_PROXY_H_

#include <functional>
#include <string>

namespace crossdesk {
struct HttpProxyRoute {
  std::string url, username, password;
  bool valid = true;
};
struct HttpProxyResult {
  bool ok = false;
  bool certificate_error = false;
  long status = 0;
  long connect_status = 0;
};
HttpProxyResult GetViaProxy(const HttpProxyRoute& proxy, const std::string& url,
    bool redirects, long timeout_seconds, const std::function<bool(const char*, size_t)>& receive,
    const std::function<bool()>& cancelled = {});
}  // namespace crossdesk
#endif
