/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-16
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DEVICE_CLI_H_
#define _DEVICE_CLI_H_

#ifdef _WIN32
#include <windows.h>
#endif

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <nlohmann/json.hpp>

namespace crossdesk::device_cli {

inline constexpr std::size_t kMaxMessage = 4096;
inline constexpr std::chrono::milliseconds kConnectTimeout{3000};
// The owner must have time to report a timeout before the caller gives up.
inline constexpr std::chrono::seconds kOperationTimeout{28};
inline constexpr std::chrono::milliseconds kReplyTimeout =
    kOperationTimeout + std::chrono::seconds(4);

enum class Code {
  Ok = 0,
  Internal = 1,
  Invalid = 2,
  Access = 3,
  Busy = 4,
  Offline = 5,
  Rejected = 6,
  Timeout = 7,
  Storage = 8,
  Confirmation = 9,
  IpOnly = 10,
  Tls = 11,
  Recovery = 12,
  Unavailable = 13
};

struct Result {
  Code code;
  nlohmann::json data = nullptr;
  std::string Encode() const;
  static Result Decode(std::string_view message);
};

enum class Operation { Status, Password, Server, Turn };
struct Command {
  Operation operation;
  std::string value;
  std::string Encode() const;
  static std::optional<Command> Decode(std::string_view message);
};

int Run(int argc, char* argv[]);
Result Dispatch(int argc, char* argv[]);
Result Forward(const Command& command, bool machine);
bool ValidArgument(const Command& command);
Result RunStandalone(const Command& command, bool machine);

// Only the registration owner listens. A single exchange is serviced from
// its main loop so the CLI never mutates GUI/host state on an IPC thread.
class Listener {
 public:
  explicit Listener(bool machine);
  ~Listener();
  Listener(const Listener&) = delete;
  Listener& operator=(const Listener&) = delete;
  std::optional<Command> Poll();
  void Reply(const Result& result);

 private:
#ifdef _WIN32
  HANDLE pipe_ = INVALID_HANDLE_VALUE;
  ULONGLONG deadline_ = 0;
  bool replied_ = false;
#else
  int socket_ = -1;
  int client_ = -1;
  std::chrono::steady_clock::time_point deadline_{};
#endif
};

}  // namespace crossdesk::device_cli

#endif
