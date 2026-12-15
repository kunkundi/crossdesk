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

HttpProxyResult GetViaProxy(const HttpProxyRoute& proxy, const std::string& url,
    bool redirects, long timeout_seconds, const std::function<bool(const char*, size_t)>& receive,
    const std::function<bool()>& cancelled) {
  if (proxy.url.empty() || !InitializeCurl()) return {};
  auto handle = MakeHttpsRequest(proxy, url, redirects, timeout_seconds);
  auto* c = handle.get();
  if (!c) return {};
  auto set = [c](CURLoption option, auto value) { return curl_easy_setopt(c, option, value) == CURLE_OK; };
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
