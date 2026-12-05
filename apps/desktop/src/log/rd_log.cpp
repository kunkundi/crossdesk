#include "rd_log.h"
#include "build_identity.h"

#if __has_include("build_identity_generated.h")
#include "build_identity_generated.h"
#else
#define CROSSDESK_BUILD_REVISION "unknown"
#define CROSSDESK_BUILD_STATE "unknown"
#define MINIRTC_BUILD_REVISION "unknown"
#define MINIRTC_BUILD_STATE "unknown"
#endif

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string_view>
#include <vector>

#include "spdlog/sinks/rotating_file_sink.h"
#include "spdlog/sinks/stdout_color_sinks.h"
#if defined(__OHOS__)
#include <hilog/log.h>
#include "spdlog/sinks/base_sink.h"
#endif

namespace crossdesk {

namespace {

#if defined(__OHOS__)
class HarmonyLogSink final : public spdlog::sinks::base_sink<std::mutex> {
  void sink_it_(const spdlog::details::log_msg& message) override {
    spdlog::memory_buf_t formatted;
    formatter_->format(message, formatted);
    const std::string text(formatted.data(), formatted.size());
    const auto level = message.level >= spdlog::level::err ? LOG_ERROR :
        message.level >= spdlog::level::warn ? LOG_WARN : LOG_INFO;
    OH_LOG_Print(LOG_APP, level, 0, "CrossDeskDesktop", "%{public}s", text.c_str());
  }
  void flush_() override {}
};
#endif

bool DefaultDebugLoggingEnabled() {
#ifdef CROSSDESK_DEBUG
  return true;
#else
  const char* env = std::getenv("CROSSDESK_LOG_LEVEL");
  return env && (std::string_view(env) == "debug" ||
                 std::string_view(env) == "DEBUG");
#endif
}

std::string g_log_dir = "logs";
std::string g_logger_name = LOGGER_NAME;
std::once_flag g_logger_once_flag;
std::mutex g_logger_mutex;
std::shared_ptr<spdlog::logger> g_logger;
std::atomic<bool> g_debug_logging_enabled{DefaultDebugLoggingEnabled()};

std::string NormalizeLogDirectory(const std::string& log_dir) {
  const std::filesystem::path path = log_dir.empty() ? "logs" : log_dir;
  std::error_code ec;
  const auto absolute = std::filesystem::absolute(path, ec);
  return (ec ? path : absolute).lexically_normal().string();
}

}  // namespace

const BuildIdentity& GetBuildIdentity() {
  static constexpr BuildIdentity identity{CROSSDESK_BUILD_REVISION,
                                           CROSSDESK_BUILD_STATE,
                                           MINIRTC_BUILD_REVISION,
                                           MINIRTC_BUILD_STATE};
  return identity;
}

void InitLogger(const std::string& log_dir, const std::string& logger_name) {
  const auto directory = NormalizeLogDirectory(log_dir);
  std::lock_guard<std::mutex> lock(g_logger_mutex);
  if (g_logger) {
    if (directory != g_log_dir || logger_name != g_logger_name) {
      g_logger->warn(
          "InitLogger called after logger initialized. Keeping existing "
          "logger");
      SPDLOG_LOGGER_DEBUG(g_logger, "Keeping logger {} in {}", g_logger_name,
                          g_log_dir);
    }
    return;
  }

  g_log_dir = directory;
  g_logger_name = logger_name;
}

std::shared_ptr<spdlog::logger> get_logger() {
  std::call_once(g_logger_once_flag, []() {
    std::lock_guard<std::mutex> lock(g_logger_mutex);
    g_log_dir = NormalizeLogDirectory(g_log_dir);

    std::error_code ec;
    std::filesystem::create_directories(g_log_dir, ec);

    // Reuse the same rotation set across restarts. Timestamped base names
    // give each launch its own backups and let the directory grow forever.
    auto file_sink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
        g_log_dir + "/" + g_logger_name + ".log", 5 * 1024 * 1024, 3);

    std::vector<spdlog::sink_ptr> sinks;
#if defined(__OHOS__)
    sinks.push_back(std::make_shared<HarmonyLogSink>());
#else
    sinks.push_back(std::make_shared<spdlog::sinks::stdout_color_sink_mt>());
#endif
    sinks.push_back(file_sink);

    auto logger = std::make_shared<spdlog::logger>(g_logger_name, sinks.begin(),
                                                   sinks.end());
    logger->set_level(g_debug_logging_enabled.load(std::memory_order_relaxed)
                          ? spdlog::level::debug
                          : spdlog::level::info);
    logger->flush_on(spdlog::level::info);
    spdlog::register_logger(logger);
    logger->info("Logger initialized");
    const auto& identity = GetBuildIdentity();
    logger->info("Build identity: CrossDesk={} ({}) MiniRTC={} ({})",
                 identity.crossdesk_revision, identity.crossdesk_state,
                 identity.minirtc_revision, identity.minirtc_state);
    SPDLOG_LOGGER_DEBUG(logger, "Log file: {}", file_sink->filename());
    g_logger = std::move(logger);
  });

  return g_logger;
}

void SetDebugLoggingEnabled(bool enabled) {
  const bool previous =
      g_debug_logging_enabled.exchange(enabled, std::memory_order_acq_rel);
  auto logger = get_logger();
  logger->set_level(enabled ? spdlog::level::debug : spdlog::level::info);
  if (previous != enabled) {
    logger->info("Debug logging {}", enabled ? "enabled" : "disabled");
  }
  logger->flush();
}

bool IsDebugLoggingEnabled() {
  return g_debug_logging_enabled.load(std::memory_order_relaxed);
}

void FlushLoggers() {
  spdlog::apply_all([](const std::shared_ptr<spdlog::logger>& logger) {
    if (logger) logger->flush();
  });
}
}  // namespace crossdesk
