/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-15
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _HTTPS_REQUEST_H_
#define _HTTPS_REQUEST_H_

#include "https_proxy.h"

#include <curl/curl.h>
#include <memory>

namespace crossdesk {
struct CurlCleanup {
  void operator()(CURL* handle) const { curl_easy_cleanup(handle); }
};
using HttpsRequest = std::unique_ptr<CURL, CurlCleanup>;

// Initialize libcurl before creating either easy or multi handles.
bool InitializeCurl();
HttpsRequest MakeHttpsRequest(const HttpProxyRoute& proxy, const std::string& url, bool redirects,
                              long timeout_seconds);
}  // namespace crossdesk

#endif
