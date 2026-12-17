#include "https_request.h"

namespace crossdesk {
bool InitializeCurl() {
  static const auto initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
  return initialized == CURLE_OK;
}

HttpsRequest MakeHttpsRequest(const HttpProxyRoute& proxy, const std::string& url,
                              bool redirects, long timeout_seconds) {
  if (!proxy.valid) return {};
  HttpsRequest handle(curl_easy_init());
  auto* c = handle.get();
  if (!c) return {};
  auto endpoint = proxy.url;
  if (endpoint.rfind("socks5://", 0) == 0) endpoint.replace(0, 9, "socks5h://");
  auto set = [c](CURLoption option, auto value) { return curl_easy_setopt(c, option, value) == CURLE_OK; };
  // Honor the selected route even when the environment sets a proxy or no_proxy.
  // An empty CURLOPT_PROXY explicitly requests a direct connection.
  if (!set(CURLOPT_URL, url.c_str()) || !set(CURLOPT_PROXY, endpoint.c_str()) ||
      !set(CURLOPT_NOPROXY, "") || !set(CURLOPT_NOSIGNAL, 1L) ||
      !set(CURLOPT_FOLLOWLOCATION, redirects ? 1L : 0L) || !set(CURLOPT_MAXREDIRS, 4L) ||
      !set(CURLOPT_CONNECTTIMEOUT, 10L) || !set(CURLOPT_TIMEOUT, timeout_seconds) ||
      !set(CURLOPT_FAILONERROR, 1L)) return {};
#if LIBCURL_VERSION_NUM >= 0x075500
  if (!set(CURLOPT_PROTOCOLS_STR, "https") || !set(CURLOPT_REDIR_PROTOCOLS_STR, "https")) return {};
#else
  if (!set(CURLOPT_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS)) ||
      !set(CURLOPT_REDIR_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS))) return {};
#endif
  if (!proxy.url.empty() && !proxy.username.empty() && (!set(CURLOPT_PROXYUSERNAME, proxy.username.c_str()) ||
      !set(CURLOPT_PROXYPASSWORD, proxy.password.c_str()) || !set(CURLOPT_PROXYAUTH, static_cast<long>(CURLAUTH_BASIC)))) return {};
  return handle;
}

}  // namespace crossdesk
