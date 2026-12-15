#include "updater/update_core.h"

#include "network/https_request.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace crossdesk::updater {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::uint64_t kMiB = 1024 * 1024;
constexpr auto kTimeout = std::chrono::seconds(30min);
constexpr std::size_t kInitialConcurrency = 4;
constexpr std::size_t kMaxConcurrency = 8;
constexpr unsigned kMaxRetries = 2;
constexpr auto kPoll = 100ms;

// Compare whole two-second windows, including bytes from unfinished ranges.
// Once a probe loses throughput, stay at the last useful concurrency.
struct Concurrency {
  std::size_t limit = kInitialConcurrency;
  Clock::time_point since = Clock::now();
  std::uint64_t previous_bytes = 0;
  double baseline = 0;
  bool settled = false;

  void Observe(Clock::time_point now, std::uint64_t bytes, std::uint64_t remaining) {
    if (settled || now - since < 2s) return;
    const double rate =
        (bytes - previous_bytes) / std::chrono::duration<double>(now - since).count();
    previous_bytes = bytes;
    since = now;
    if (baseline > 0 && rate < baseline * 1.10) {
      limit -= 2;
      settled = true;
      return;
    }
    if (limit == kMaxConcurrency || (baseline > 0 && rate <= baseline * 1.20) ||
        remaining < rate * 3) {
      settled = true;
      return;
    }
    if (limit == kInitialConcurrency && rate < 1.6 * kMiB) return;
    baseline = rate;
    limit += 2;
  }
};

struct Part {
  std::uint64_t offset, length;
  unsigned retries = 0;
};

struct Transfer {
  HttpsRequest request;
  Part part;
  std::ofstream& output;
  const std::atomic<bool>& cancel;
  std::string expected_range;
  std::uint64_t received = 0;
  bool range_verified = false;

  static size_t Header(char* data, size_t size, size_t count, void* context) {
    auto& t = *static_cast<Transfer*>(context);
    const size_t length = size * count;
    std::string_view line(data, length);
    if (line.substr(0, 5) == "HTTP/") t.range_verified = false;
    constexpr std::string_view name = "Content-Range:";
    if (length >= name.size() && curl_strnequal(data, name.data(), name.size())) {
      line.remove_prefix(name.size());
      const auto start = line.find_first_not_of(" \t");
      const auto end = line.find_last_not_of(" \t\r\n");
      if (start == line.npos || end == line.npos || t.range_verified ||
          end - start + 1 != t.expected_range.size() ||
          !curl_strnequal(line.data() + start, t.expected_range.c_str(), t.expected_range.size()))
        return 0;
      t.range_verified = true;
    }
    return length;
  }

  static size_t Write(char* data, size_t size, size_t count, void* context) {
    auto& t = *static_cast<Transfer*>(context);
    const size_t length = size * count;
    long status = 0;
    curl_easy_getinfo(t.request.get(), CURLINFO_RESPONSE_CODE, &status);
    if (t.cancel || length > t.part.length - t.received) return 0;
    if (t.expected_range.empty()) {
      if (status != 200) return 0;
    } else if (status != 206 || !t.range_verified) {
      return 0;
    }
    // All callbacks run on the download worker, so seeks and writes cannot race.
    try {
      t.output.seekp(static_cast<std::streamoff>(t.part.offset + t.received));
      t.output.write(data, static_cast<std::streamsize>(length));
      if (!t.output) return 0;
    } catch (...) {
      return 0;
    }
    t.received += length;
    return length;
  }
};

void Check(CURLMcode code) {
  if (code != CURLM_OK) throw std::runtime_error(curl_multi_strerror(code));
}

bool Transient(CURLcode code, long status) {
  return status == 429 || status == 408 || (status >= 500 && status <= 599) ||
         code == CURLE_OPERATION_TIMEDOUT || code == CURLE_PARTIAL_FILE ||
         code == CURLE_COULDNT_RESOLVE_HOST || code == CURLE_COULDNT_RESOLVE_PROXY ||
         code == CURLE_GOT_NOTHING || code == CURLE_RECV_ERROR || code == CURLE_SEND_ERROR ||
         code == CURLE_COULDNT_CONNECT;
}

// The multi handle owns a shared connection pool. Detach every easy handle
// before releasing it, including on cancellation and fallback to a plain GET.
class Download {
 public:
  Download(const Artifact& artifact, const HttpProxyRoute& proxy, std::atomic<int>& progress,
           const std::atomic<bool>& cancel, Clock::time_point deadline)
      : artifact_(artifact),
        proxy_(proxy),
        progress_(progress),
        cancel_(cancel),
        deadline_(deadline) {
    if (!multi_) throw std::runtime_error("Cannot initialize update download");
  }

  ~Download() {
    for (const auto& entry : active_) curl_multi_remove_handle(multi_.get(), entry.first);
  }

  bool Run(const fs::path& destination, bool ranges) {
    file_.open(destination, std::ios::binary | std::ios::trunc);
    if (!file_) throw std::runtime_error("Cannot create update download");
    const auto chunk = ranges ? kMiB : artifact_.size;
    for (std::uint64_t pos = 0; pos < artifact_.size; pos += chunk)
      pending_.push_back({pos, std::min(chunk, artifact_.size - pos)});

    // Probe with the first real part. Start its peers as soon as the first
    // bytes confirm range support, without downloading multiple full bodies.
    bool confirmed = false;
    while (!pending_.empty() || !active_.empty()) {
      const auto now = Clock::now();
      if (cancel_) throw std::runtime_error("Update cancelled");
      if (now >= deadline_) throw TransientDownloadError("Update download timed out");
      const auto limit = confirmed ? concurrency_.limit : 1;
      while (!pending_.empty() && active_.size() < limit && now >= resume_) {
        throttled_ = false;
        Start(pending_.front(), ranges);
        pending_.pop_front();
      }
      if (active_.empty()) {
        std::this_thread::sleep_for(kPoll);
        continue;
      }
      int running = 0;
      Check(curl_multi_perform(multi_.get(), &running));
      int queued = 0;
      while (auto* msg = curl_multi_info_read(multi_.get(), &queued)) {
        if (msg->msg == CURLMSG_DONE && !Finish(msg->easy_handle, msg->data.result, ranges))
          return false;
      }
      auto bytes = completed_;
      for (const auto& entry : active_) bytes += entry.second.received;
      // Retried parts must not move the progress bar backwards. Only the
      // final size and hash check can publish 100%.
      const int percent = static_cast<int>(bytes * 100 / artifact_.size);
      if (percent > progress_) progress_ = std::min(percent, 99);
      if (ranges && bytes) {
        confirmed = true;
        concurrency_.Observe(Clock::now(), bytes, artifact_.size - bytes);
      }
      if (!pending_.empty() && active_.size() < concurrency_.limit && confirmed &&
          Clock::now() >= resume_)
        continue;
      if (!active_.empty())
        Check(curl_multi_poll(multi_.get(), nullptr, 0, static_cast<int>(kPoll.count()), nullptr));
    }
    file_.close();
    if (!file_ || completed_ != artifact_.size)
      throw std::runtime_error("Incomplete update download");
    return true;
  }

 private:
  void Start(Part part, bool ranges) {
    auto request =
        MakeHttpsRequest(proxy_, artifact_.url, false, static_cast<long>(kTimeout.count()));
    auto* c = request.get();
    if (!c) throw std::runtime_error("Cannot initialize update request");
    auto& t =
        active_.emplace(c, Transfer{std::move(request), part, file_, cancel_, {}}).first->second;
    auto set = [c](CURLoption option, auto value) {
      if (curl_easy_setopt(c, option, value) != CURLE_OK)
        throw std::runtime_error("Cannot configure update request");
    };
    if (ranges) {
      const auto range =
          std::to_string(part.offset) + "-" + std::to_string(part.offset + part.length - 1);
      t.expected_range = "bytes " + range + "/" + std::to_string(artifact_.size);
      set(CURLOPT_RANGE, range.c_str());
    }
#if defined(__linux__) && !defined(__OHOS__)
    for (const char* path :
         {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt"}) {
      if (fs::exists(path)) {
        set(CURLOPT_CAINFO, path);
        break;
      }
    }
#endif
    set(CURLOPT_LOW_SPEED_LIMIT, 1L);
    set(CURLOPT_LOW_SPEED_TIME, 30L);
    set(CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L);
    set(CURLOPT_HEADERFUNCTION, &Transfer::Header);
    set(CURLOPT_HEADERDATA, &t);
    set(CURLOPT_WRITEFUNCTION, &Transfer::Write);
    set(CURLOPT_WRITEDATA, &t);
    Check(curl_multi_add_handle(multi_.get(), c));
  }

  bool Finish(CURL* handle, CURLcode result, bool ranges) {
    auto& t = active_.at(handle);
    long status = 0;
    curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status);
    if (cancel_) throw std::runtime_error("Update cancelled");
    if (ranges && (status == 200 || status == 416)) return false;
    const bool valid =
        result == CURLE_OK && status == (ranges ? 206 : 200) && (!ranges || t.range_verified);
    if (valid && t.received == t.part.length) {
      completed_ += t.received;
    } else if (valid || Transient(result, status)) {
      // A short chunked response can end without a libcurl error.
      Retry(t, status);
    } else {
      if (status >= 400)
        throw std::runtime_error("Update download failed: HTTP " + std::to_string(status));
      throw std::runtime_error("Update download failed");
    }
    Check(curl_multi_remove_handle(multi_.get(), handle));
    active_.erase(handle);
    return true;
  }

  void Retry(Transfer& t, long status) {
    const auto now = Clock::now();
    curl_off_t retry_after = 0;
    curl_easy_getinfo(t.request.get(), CURLINFO_RETRY_AFTER, &retry_after);
    // Carry the longest outstanding server delay across whole-package retries.
    const auto delay = std::max(std::chrono::seconds(retry_after), 1s * (1 << t.part.retries));
    if (t.part.retries >= kMaxRetries || delay >= kTimeout || now + delay >= deadline_) {
      const auto remaining = std::chrono::ceil<std::chrono::seconds>(resume_ - now);
      throw TransientDownloadError(
          status >= 400 ? "Update download failed: HTTP " + std::to_string(status)
                        : "Update download failed",
          std::max(remaining, delay));
    }
    // Several concurrent responses may report the same throttling event.
    // Drain requests already in flight and stop probing for this download.
    if (status == 429 && !throttled_) {
      concurrency_.limit = std::max<std::size_t>(1, concurrency_.limit / 2);
      throttled_ = true;
    }
    concurrency_.settled = true;
    resume_ = std::max(resume_, now + delay);
    ++t.part.retries;
    pending_.push_front(t.part);
  }

  const Artifact& artifact_;
  const HttpProxyRoute& proxy_;
  std::atomic<int>& progress_;
  const std::atomic<bool>& cancel_;
  Clock::time_point deadline_, resume_{};
  Concurrency concurrency_;
  bool throttled_ = false;
  std::unique_ptr<CURLM, decltype(&curl_multi_cleanup)> multi_{curl_multi_init(),
                                                               curl_multi_cleanup};
  std::ofstream file_;
  std::deque<Part> pending_;
  std::map<CURL*, Transfer> active_;
  std::uint64_t completed_ = 0;
};
}  // namespace

void DownloadPackage(const Artifact& artifact, const fs::path& destination,
                     std::atomic<int>& progress, const std::atomic<bool>& cancel,
                     const HttpProxyRoute& proxy) {
  if (!proxy.valid) throw std::runtime_error("Update proxy configuration unavailable");
  if (!artifact.size || artifact.size > kMaxPackageSize ||
      artifact.url != std::string(kDownloadOrigin) + "/" + artifact.filename)
    throw std::runtime_error("Invalid update request");
  if (!InitializeCurl()) throw std::runtime_error("Cannot initialize update download");
  const auto deadline = Clock::now() + kTimeout;
  const auto run = [&](bool ranges) {
    return Download(artifact, proxy, progress, cancel, deadline).Run(destination, ranges);
  };
  if (artifact.size <= kMiB || !run(true)) run(false);
  if (cancel) throw std::runtime_error("Update cancelled");
  VerifyPackage(destination, artifact);
  progress = 100;
}
}  // namespace crossdesk::updater
