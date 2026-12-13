#include "https_proxy.h"

#include <curl/curl.h>
#include <memory>

namespace crossdesk {
HttpProxyResult GetViaProxy(const HttpProxyRoute& proxy, const std::string& url,
    bool redirects, long timeout_seconds, const std::function<bool(const char*, size_t)>& receive,
    const std::function<bool()>& cancelled) {
  static const auto initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
  if (!proxy.valid || proxy.url.empty() || initialized != CURLE_OK) return {};
  std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle(curl_easy_init(), curl_easy_cleanup);
  auto* c = handle.get();
  if (!c) return {};
  auto endpoint = proxy.url;
  if (endpoint.rfind("socks5://", 0) == 0) endpoint.replace(0, 9, "socks5h://");
  auto set = [c](CURLoption option, auto value) { return curl_easy_setopt(c, option, value) == CURLE_OK; };
  // An explicitly enabled application proxy also applies on networks with no_proxy set.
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
  if (!proxy.username.empty() && (!set(CURLOPT_PROXYUSERNAME, proxy.username.c_str()) ||
      !set(CURLOPT_PROXYPASSWORD, proxy.password.c_str()) || !set(CURLOPT_PROXYAUTH, static_cast<long>(CURLAUTH_BASIC)))) return {};
  using Receiver = std::function<bool(const char*, size_t)>;
  if (!set(CURLOPT_WRITEDATA, &receive) || !set(CURLOPT_WRITEFUNCTION,
      +[](char* bytes, size_t unit, size_t count, void* arg) -> size_t {
        try { return (*static_cast<const Receiver*>(arg))(bytes, unit * count) ? unit * count : 0; }
        catch (...) { return 0; }
      })) return {};
  if (cancelled && (!set(CURLOPT_NOPROGRESS, 0L) || !set(CURLOPT_XFERINFODATA, &cancelled) ||
      !set(CURLOPT_XFERINFOFUNCTION, +[](void* arg, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
        return (*static_cast<const std::function<bool()>*>(arg))() ? 1 : 0;
      }))) return {};
  const auto code = curl_easy_perform(c);
  HttpProxyResult result;
  curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &result.status);
  curl_easy_getinfo(c, CURLINFO_HTTP_CONNECTCODE, &result.connect_status);
  result.ok = code == CURLE_OK && result.status == 200;
  result.certificate_error = code == CURLE_PEER_FAILED_VERIFICATION;
  return result;
}
}  // namespace crossdesk
