#include "cli/device_cli.h"

#include <algorithm>
#include <array>
#include <iostream>

#include "platform/single_instance.h"
#ifdef _WIN32
#include "platform/windows/service/autostart_control.h"
#include "shared_identity.h"
#include "unattended_config.h"
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace crossdesk::device_cli {
namespace {
constexpr std::array kCommands{"--device-status", "--device-set-password", "--device-set-server",
                               "--device-set-turn"};
constexpr std::array kErrors{
    "",        "internal_error", "invalid_argument",  "access_denied",   "busy",
    "offline", "rejected",       "timeout",           "storage_error",   "confirmation_required",
    "ip_only", "tls_error",      "recovery_required", "host_unavailable"};

static_assert(kCommands.size() == static_cast<size_t>(Operation::Turn) + 1);
static_assert(kErrors.size() == static_cast<size_t>(Code::Unavailable) + 1);

std::optional<Command> Parse(std::string_view name, std::string_view value) {
  const auto it = std::find(kCommands.begin(), kCommands.end(), name);
  if (it == kCommands.end() || value.size() > 1024 ||
      value.find_first_of("\r\n\0", 0, 3) != std::string_view::npos)
    return {};
  const auto op = static_cast<Operation>(it - kCommands.begin());
  if ((op == Operation::Status) != value.empty()) return {};
  if (op == Operation::Password &&
      (value.size() != 6 ||
       value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") !=
           std::string_view::npos))
    return {};
  Command command{op, std::string(value)};
  if (!ValidArgument(command)) return {};
  return command;
}

bool PasswordInputRedirected() {
#ifdef _WIN32
  const auto type = GetFileType(GetStdHandle(STD_INPUT_HANDLE));
  return type == FILE_TYPE_PIPE || type == FILE_TYPE_DISK;
#else
  struct stat info{};
  return fstat(STDIN_FILENO, &info) == 0 && (S_ISFIFO(info.st_mode) || S_ISREG(info.st_mode));
#endif
}
}  // namespace

std::string Command::Encode() const {
  return std::string(kCommands.at(static_cast<size_t>(operation))) + '\n' + value;
}

std::optional<Command> Command::Decode(std::string_view message) {
  const auto split = message.find('\n');
  if (split == std::string_view::npos) return {};
  return Parse(message.substr(0, split), message.substr(split + 1));
}

std::string Result::Encode() const {
  const auto error = kErrors.at(static_cast<size_t>(code));
  const nlohmann::json reply{
      {"ok", code == Code::Ok},
      {"code", static_cast<int>(code)},
      {"error", code == Code::Ok ? nlohmann::json(nullptr) : nlohmann::json(error)},
      {"data", data}};
  return reply.dump(-1, ' ', true, nlohmann::json::error_handler_t::replace);
}

Result Result::Decode(std::string_view message) {
  const auto json = nlohmann::json::parse(message, nullptr, false);
  if (!json.is_object() || !json.contains("code") || !json["code"].is_number_unsigned() ||
      json["code"] >= kErrors.size() || !json.contains("data"))
    return {Code::Internal};
  return {static_cast<Code>(json["code"].get<int>()), json["data"]};
}

Result Dispatch(int argc, char* argv[]) {
  const std::string_view name = argv[1];
  if (name == "--device-help" && argc == 2)
    return {Code::Ok,
            {{"commands",
              {"--device-status", "--device-set-password < stdin",
               "--device-set-server public|host:port[/path]",
               "--device-set-turn off|auto|udp|tcp|relay"}},
             {"errors", kErrors}}};
  std::string value;
  if (name == "--device-set-password") {
    // Never accept a secret in argv, or echo it in a console.
    if (argc != 2 || !PasswordInputRedirected()) return {Code::Invalid};
    char line[9]{};
    std::cin.getline(line, sizeof(line));
    if (std::cin.fail()) return {Code::Invalid};
    value.assign(line, static_cast<size_t>(std::cin.gcount()) - (std::cin.eof() ? 0 : 1));
    if (!value.empty() && value.back() == '\r') value.pop_back();
  } else if (name == "--device-status") {
    if (argc != 2) return {Code::Invalid};
  } else {
    if (argc != 3) return {Code::Invalid};
    value = argv[2];
  }
  const auto command = Parse(name, value);
  if (!command) return {Code::Invalid};

  platform::SingleInstanceGuard service, client;
  std::string reason;
  const auto lease = service.TryAcquire(platform::InstanceRole::kServiceCli, reason);
  if (lease == platform::InstanceResult::kError) return {Code::Access};
  if (lease != platform::InstanceResult::kAcquired) return {Code::Busy};
#ifdef _WIN32
  bool enabled = false;
  if (SupportsServiceAutostart() && !QueryUnattendedEnabled(enabled)) return {Code::Access};
  const bool machine =
      SupportsServiceAutostart() &&
      (enabled || IsSharedIdentityServiceConfigured() || SharedHostIdentity::Configured());
  if (machine && !IsAdministratorProcess() && !IsLocalSystemProcess()) return {Code::Access};
#else
  constexpr bool machine = false;
#endif
  const auto acquired = client.TryAcquire(platform::InstanceRole::kClient, reason);
  if (acquired == platform::InstanceResult::kError) return {Code::Access};
  if (acquired == platform::InstanceResult::kAlreadyRunning) return Forward(*command, machine);
#ifdef _WIN32
  if (machine && SharedHostIdentity::GuiPresent()) return Forward(*command, true);
  if (enabled) {
    const auto result = Forward(*command, true);
    // A disarmed or stopped service may have no live command endpoint.
    // Only a read can safely fall back to the protected machine snapshot.
    if (command->operation != Operation::Status || result.code != Code::Unavailable) return result;
  }
#endif
  return RunStandalone(*command, machine);
}

}  // namespace crossdesk::device_cli
