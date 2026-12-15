#include "updater/update_controller.h"
#include "updater/update_platform.h"
#include "common/filesystem_utf8.h"
#include "common/private_file.h"

#include <algorithm>
#include <array>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace crossdesk::updater {
namespace {
using namespace std::chrono_literals;
constexpr std::array<std::chrono::seconds, 5> kDownloadRetryDelays{1min, 5min, 15min, 30min, 6h};

// Keep at most one complete download. Its contents are trusted only after
// verification against the current signed manifest, even across restarts.
bool CachedPackage(const fs::path& package, const Artifact& artifact) {
  std::error_code error;
  if (!fs::is_regular_file(fs::symlink_status(package, error))) return false;
  try {
    private_file::EnsureDirectory(package.parent_path());
    VerifyPackage(package, artifact);
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

void Prefetch(const fs::path& package, const Artifact& artifact, std::atomic<int>& progress,
              const std::atomic<bool>& cancel, const HttpProxyRoute& proxy) {
  if (CachedPackage(package, artifact)) return;
  private_file::EnsureDirectory(package.parent_path());
  fs::remove(package);
  const auto partial = package.parent_path() / "package.partial";
  fs::remove(partial);
  try {
    DownloadPackage(artifact, partial, progress, cancel, proxy);
    if (cancel) throw std::runtime_error("Update cancelled");
    fs::rename(partial, package);
  } catch (...) {
    std::error_code ignored;
    fs::remove(partial, ignored);
    throw;
  }
}
}  // namespace

Controller::Controller(fs::path cache) : cache_(std::move(cache)) {
  // A previous result survives a restart. Incomplete jobs are never replayed.
  try {
    const auto previous = PathFromUtf8(ReadText(cache_ / "last-update", 32768));
    // Do not automatically repeat the same installation after a failed
    // restart (including a declined Windows authorization prompt).
    try {
      const auto request = nlohmann::json::parse(ReadText(previous / "request.json"));
      candidate_ = deferred_envelope_ = request.value("envelope", std::string{});
    } catch (const std::exception&) {}
    if (!fs::exists(previous / "result.json")) {
      state_ = State::Failed;
      error_ = "The previous update was interrupted. Download and retry.\n" + PathUtf8(previous);
      return;
    }
    const auto result = nlohmann::json::parse(ReadText(previous / "result.json"));
    if (!result.value("success", false)) {
      state_ = State::Failed;
      error_ = result.value("error", std::string("Update did not complete")) +
               "\n" + PathUtf8(previous);
    } else if (fs::exists(previous / "started")) {
      // Retire receipts confirmed by older clients too, before temporary
      // storage is cleaned by the OS and a successful update looks interrupted.
      fs::remove(cache_ / "last-update");
    }
  } catch (const std::exception&) {}
}
void Controller::ConfirmStartup() {
  try {
    const auto previous = PathFromUtf8(ReadText(cache_ / "last-update", 32768));
    const auto result = nlohmann::json::parse(ReadText(previous / "result.json"));
    if (!result.value("success", false)) return;
    const auto request = nlohmann::json::parse(ReadText(previous / "request.json"));
    const auto artifact = VerifyEnvelope(request.at("envelope").get<std::string>(), PublicKey(),
                                         PlatformKey(ExecutablePath()), "0.0.0");
    auto built = BuildVersion();
    if (!built.empty() && built[0] == 'v') built.erase(0, 1);
    if (artifact.version == built) {
      WriteText(previous / "started", "started\n");
      // Acknowledge the coordinator first. Successful startup no longer needs
      // a persistent pointer into a temporary job directory.
      fs::remove(cache_ / "last-update");
    }
  } catch (const std::exception&) {}
}
Controller::~Controller() {
  Cancel();
  if (pending_.valid()) {
    try {
      const auto prepared = pending_.get();
      if (!prepared.empty()) WriteText(prepared / "cancel", "cancel\n");
    } catch (const std::exception&) {}
  }
}
bool Controller::Supported() const {
  try {
    return PublicKey().size() == 64 && SupportedInstallation(ExecutablePath());
  } catch (const std::exception&) { return false; }
}
bool Controller::Available(const std::string& envelope, const std::string& version) const {
  if (envelope.empty() || version.empty()) return false;
  if (checked_envelope_ != envelope) {
    checked_envelope_ = envelope;
    verified_version_.clear();
    try {
      const auto application = ExecutablePath();
      if (SupportedInstallation(application))
        verified_version_ = VerifyEnvelope(envelope, PublicKey(), PlatformKey(application),
                                           BuildVersion()).version;
    } catch (const std::exception&) {}
  }
  return verified_version_ == version;
}
void Controller::Defer(const std::string& envelope) {
  deferred_envelope_ = envelope;
  idle_since_.reset();
}
bool Controller::ScheduleAutomatic(const std::string* envelope, AutomaticUpdate options,
                                   const std::function<HttpProxyRoute()>& proxy,
                                   Clock::time_point now) {
  const bool current = envelope && *envelope == candidate_;
  if (busy()) {
    if (downloading_in_background() && (!current || !options.download)) Cancel();
    if (installing_when_idle() && !cancel_ && (!current || !options.install || !options.idle)) {
      // Re-arm after interrupted downloads, but never prompt twice for the
      // same installation after the coordinator has requested authorization.
      if (state_ == State::Downloading) deferred_envelope_.clear();
      Cancel();
    }
    return false;
  }
  if (state_ == State::WaitingToRetry && (!options.download || !current)) Cancel();
  if (!envelope || envelope->empty() || state_ == State::Ready) {
    idle_since_.reset();
    return false;
  }
  if (!current) {
    if (state_ == State::Downloaded || (state_ == State::Failed && !candidate_.empty())) {
      state_ = State::Idle;
      error_.clear();
    }
    candidate_ = *envelope;
    idle_since_.reset();
  }
  // Starting a background job would dismiss a pending manual confirmation.
  if (state_ == State::Failed || options.confirming) return false;
  if (options.download && (state_ == State::Idle || state_ == State::WaitingToRetry)) {
    if (state_ == State::WaitingToRetry && now < deadline_) return false;
    Begin(Action::Download, *envelope, proxy());
    return false;
  }
  const bool scheduled = kSupportsIdleInstall && options.install &&
                         *envelope != deferred_envelope_;
  if (!scheduled || !options.idle) {
    idle_since_.reset();
    return scheduled;
  }
  if (!idle_since_) idle_since_ = now;
  if (now - *idle_since_ < std::chrono::minutes(5)) return true;
  Begin(Action::IdleInstall, *envelope, proxy());
  return false;
}
void Controller::Start(const std::string& envelope, HttpProxyRoute proxy) {
  if (!busy() && state_ != State::Ready)
    Begin(Action::ManualInstall, envelope, std::move(proxy));
}
void Controller::Begin(Action action, const std::string& envelope, HttpProxyRoute proxy) {
  if (action != Action::Download || state_ != State::WaitingToRetry) retry_step_ = 0;
  candidate_ = envelope;
  action_ = action;
  idle_since_.reset();
  if (action != Action::Download) Defer(envelope);
  error_.clear();
  progress_ = 0;
  cancel_ = false;
  state_ = state_ == State::Downloaded ? State::Preparing : State::Downloading;
  job_.clear();
  try {
    pending_ = std::async(std::launch::async, [this, action, envelope, proxy = std::move(proxy)] {
      const auto application = ExecutablePath();
      if (!SupportedInstallation(application)) throw std::runtime_error("Unsupported installation");
      const auto artifact = VerifyEnvelope(envelope, PublicKey(), PlatformKey(application), BuildVersion());
      const auto package = cache_ / "updates" / "package";
      if (action == Action::Download) {
        Prefetch(package, artifact, progress_, cancel_, proxy);
        return fs::path{};  // No request, helper, or system authorization.
      }
      const auto job = PrivateDirectory();
      try {
        WriteText(job / "request.json", nlohmann::json{
            {"application", PathUtf8(application)}, {"envelope", envelope},
            {"restart_arguments", RestartArguments()}}.dump());
        if (CachedPackage(package, artifact))
          CopyPackage(package, job / artifact.filename, artifact);
        else
          DownloadPackage(artifact, job / artifact.filename, progress_, cancel_, proxy);
        if (cancel_) throw std::runtime_error("Update cancelled");
        // Relocate the coordinator so package installation can replace the
        // installed helper too. Its crypto/runtime dependencies are static.
        const auto helper = job / HelperPath(application).filename();
        fs::copy_file(HelperPath(application), helper);
        fs::permissions(helper, fs::perms::owner_all);
        if (cancel_) throw std::runtime_error("Update cancelled");
        Launch(helper, {"--coordinate", PathUtf8(job)});
        return job;
      } catch (...) {
        // Only this freshly created directory is owned by this worker.
        std::error_code ignored;
        fs::remove_all(job, ignored);
        throw;
      }
    });
  } catch (const std::exception& exception) {
    error_ = exception.what();
    state_ = State::Failed;
  }
}
bool Controller::Poll(bool allow_commit, Clock::time_point now) {
  try {
    if (pending_.valid()) {
      if (pending_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return false;
      try {
        job_ = pending_.get();
      } catch (const TransientDownloadError& failure) {
        // Never repeat an installation or an authorization prompt.
        if (cancel_ || action_ != Action::Download) throw;
        const auto delay = std::max(kDownloadRetryDelays[retry_step_], failure.retry_after);
        if (delay > std::chrono::duration_cast<std::chrono::seconds>(Clock::time_point::max() - now))
          throw;
        deadline_ = now + delay;
        if (retry_step_ + 1 < kDownloadRetryDelays.size()) ++retry_step_;
        error_ = failure.what();
        state_ = State::WaitingToRetry;
        return false;
      }
      if (action_ == Action::Download) {
        state_ = cancel_ ? State::Idle : State::Downloaded;
        return false;
      }
      // POSIX readiness includes the system authorization dialog and staging
      // the verified package; keep the GUI available while the user approves.
      deadline_ = now + 5min;
      state_ = State::Preparing;
    }
    if (state_ != State::Preparing) return false;
    if (cancel_) throw std::runtime_error("Update cancelled");
    if (fs::exists(job_ / "result.json")) {
      const auto result = nlohmann::json::parse(ReadText(job_ / "result.json"));
      throw std::runtime_error(result.value("error", std::string("Update preparation failed")));
    }
    if (allow_commit && fs::exists(job_ / "ready")) {
      WriteText(cache_ / "last-update", PathUtf8(job_));
      WriteText(job_ / "commit", "install\n");
      state_ = State::Ready;
      // Cache cleanup must not turn a committed installation into a failure.
      try {
        const auto directory = cache_ / "updates";
        if (fs::exists(directory)) {
          private_file::EnsureDirectory(directory);
          fs::remove(directory / "package");
        }
      } catch (const std::exception&) {}
      return true;
    }
    if (now >= deadline_)
      throw std::runtime_error("Update helper did not become ready");
  } catch (const std::exception& exception) {
    const bool cancelled = cancel_.load();
    if (state_ == State::Preparing) Cancel();
    error_ = exception.what();
    state_ = cancelled ? State::Idle : State::Failed;
    if (cancelled) error_.clear();
  }
  return false;
}
void Controller::Cancel() {
  cancel_ = true;
  if (state_ == State::WaitingToRetry) {
    state_ = State::Idle;
    error_.clear();
  }
  if (state_ == State::Preparing && !job_.empty()) {
    try { WriteText(job_ / "cancel", "cancel\n"); } catch (const std::exception&) {}
  }
}
}  // namespace crossdesk::updater
