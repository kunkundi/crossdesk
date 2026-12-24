/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-13
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PRIVACY_BACKEND_LINUX_H_
#define _PRIVACY_BACKEND_LINUX_H_

#include <poll.h>
#include <spawn.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <thread>

#include "privacy_backend.h"
#include "privacy_display_off.h"
#include "privacy_guard.h"

extern char** environ;

namespace crossdesk {
namespace {
using Clock = std::chrono::steady_clock;

class LinuxPrivacyBackend final : public PrivacyBackend {
 public:
  explicit LinuxPrivacyBackend(LinuxPrivacyDisplay& display)
      : display_(display), wake_(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {}
  ~LinuxPrivacyBackend() override {
    // EOF also recovers after a crash, SIGKILL, or a normal shutdown. Never
    // terminate the guard: it must finish restoring the saved display ramps.
    if (socket_ >= 0) close(socket_);
    if (wake_ >= 0) close(wake_);
    if (child_ > 0) {
      const pid_t child = child_;
      std::thread([child] {
        while (waitpid(child, nullptr, 0) < 0 && errno == EINTR) {
        }
      }).detach();
    }
  }

  PrivacyCapabilities Query() override { return QueryForMode(false); }

  PrivacyCapabilities QueryForMode(bool display_off) override {
    if (wake_ < 0)
      return {false, false, "Cannot create Linux privacy wake event"};
    if (!StartGuard()) return {false, false, failure_};
    if (!Send(display_off ? LinuxPrivacyCommand::query_display_off : LinuxPrivacyCommand::query))
      return {false, false, failure_};
    // The first query also serves automatic privacy on the first connection.
    // Bound process startup so an unavailable helper cannot stall the GUI.
    ReadReplies();
    const auto deadline = Clock::now() + std::chrono::seconds(1);
    while (socket_ >= 0 && (!discovered_ || reply_.display_off != display_off)) {
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
          deadline - Clock::now()).count();
      pollfd fd{socket_, POLLIN, 0};
      if (remaining <= 0 || poll(&fd, 1, static_cast<int>(remaining)) <= 0)
        return {false, false, "Checking Linux privacy support"};
      ReadReplies();
    }
    return {reply_.supported, reply_.input_supported,
            reply_.capability_reason[0] ? reply_.capability_reason
                                        : "Checking Linux privacy support"};
  }

  bool Enable(bool block_input, const PrivacyScreenText& text,
              std::string& error) override {
    failure_.clear();
    emergency_ = false;
    UpdateText(text);
    if (!failure_.empty()) { error = failure_; return false; }
    auto command = block_input ? LinuxPrivacyCommand::enable_blocking
                               : LinuxPrivacyCommand::enable;
    if (text.display_off)
      command = block_input ? LinuxPrivacyCommand::enable_display_off_blocking
                            : LinuxPrivacyCommand::enable_display_off;
    if (!Send(command)) {
      error = failure_;
      return false;
    }
    engaged_ = true;
    display_off_ = text.display_off;
    isolated_ = false;
    deadline_ = Clock::now() + std::chrono::seconds(12);
    ++generation_;
    last_reply_ = Clock::now();
    recovered_ = false;
    reply_.active = false;
    return true;
  }

  void UpdateText(const PrivacyScreenText& text) override {
    if (socket_ >= 0 && !Send(text.allow_local_unlock ? LinuxPrivacyCommand::allow_local_unlock
                                                    : LinuxPrivacyCommand::forbid_local_unlock))
      failure_ = "Cannot update the local privacy unlock setting";
  }
  void Recover() override {
    if (display_.state == LinuxPrivacyDisplay::State::requested)
      display_.state = LinuxPrivacyDisplay::State::releasing;
    ReadReplies();
    // In display-off mode the X11 guard owns only connection-scoped
    // resources. Its exit releases them, while EVDI recovery is independent.
    if (socket_ < 0 && display_off_ && child_ > 0) {
      const auto result = waitpid(child_, nullptr, WNOHANG);
      if (result == child_ || (result < 0 && errno == ECHILD)) {
        child_ = -1;
        engaged_ = false;
        recovered_ = true;
      }
    }
    if (recovered_) {
      failure_.clear();
      return;
    }
    if (recovering_) return;
    if (Send(LinuxPrivacyCommand::recover)) recovering_ = true;
  }
  bool IsRecovered() const override { return recovered_; }
  bool RecoveryPending() const override {
    return recovering_ || display_.state == LinuxPrivacyDisplay::State::releasing;
  }

  PrivacyHealth Poll() override {
    ReadReplies();
    if (engaged_ && Clock::now() - last_reply_ > std::chrono::seconds(1))
      failure_ = "Linux privacy guard stopped responding";
    if (engaged_ &&
        Clock::now() - last_heartbeat_ >= std::chrono::milliseconds(100)) {
      Send(LinuxPrivacyCommand::heartbeat);
      last_heartbeat_ = Clock::now();
    }
    const bool emergency = emergency_;
    emergency_ = false;
    bool ready = reply_.active;
    if (engaged_ && display_off_ && ready && failure_.empty() && !emergency) {
      // Do not switch the desktop until the guard owns local input and the
      // recovery shortcut. Neither input protection nor EVDI alone is enough.
      if (display_.state == LinuxPrivacyDisplay::State::idle)
        display_.state = LinuxPrivacyDisplay::State::requested;
      ready = reply_.isolated_output && reply_.isolated_output == display_.captured_output;
      if (ready) isolated_ = true;
      else if (isolated_) failure_ = "X11 physical display isolation was lost";
      else if (Clock::now() >= deadline_) failure_ = "Could not verify the isolated EVDI desktop";
    }
    return {failure_, emergency, ready};
  }

  void WaitForEvents(unsigned timeout_ms) override {
    pollfd fds[] = {{wake_, POLLIN, 0}, {socket_, POLLIN, 0}};
    poll(fds, 2, static_cast<int>(timeout_ms));
    uint64_t value;
    if (fds[0].revents & POLLIN) {
      while (read(wake_, &value, sizeof(value)) == sizeof(value)) {
      }
    }
  }
  void Wake() override {
    const uint64_t value = 1;
    if (wake_ >= 0) {
      const auto ignored = write(wake_, &value, sizeof(value));
      (void)ignored;
    }
  }

 private:
  bool StartGuard() {
    if (socket_ >= 0) return true;
    if (child_ > 0) {
      const auto result = waitpid(child_, nullptr, WNOHANG);
      if (result == 0) return false;
      child_ = -1;
    }
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0,
                   sockets) != 0) {
      failure_ = "Cannot create Linux privacy guard socket";
      return false;
    }
    posix_spawn_file_actions_t actions;
    int result = posix_spawn_file_actions_init(&actions);
    if (result == 0) {
      // Close the parent end first: it may occupy the guard's destination fd.
      result = posix_spawn_file_actions_addclose(&actions, sockets[0]);
      if (result == 0)
        result = posix_spawn_file_actions_adddup2(&actions, sockets[1],
                                                  kLinuxPrivacyGuardSocket);
      if (result == 0 && sockets[1] != kLinuxPrivacyGuardSocket)
        result = posix_spawn_file_actions_addclose(&actions, sockets[1]);
      if (result == 0) {
        char executable[] = "/proc/self/exe";
        char* args[] = {executable,
                        const_cast<char*>(kLinuxPrivacyGuardArgument), nullptr};
        result =
            posix_spawn(&child_, executable, &actions, nullptr, args, environ);
      }
      posix_spawn_file_actions_destroy(&actions);
    }
    close(sockets[1]);
    if (result != 0) {
      close(sockets[0]);
      child_ = -1;
      failure_ = std::string("Cannot start Linux privacy guard: ") +
                 std::strerror(result);
      return false;
    }
    socket_ = sockets[0];
    reply_ = {};
    discovered_ = false;
    generation_ = 0;
    failure_.clear();
    return true;
  }

  void LostGuard() {
    if (socket_ >= 0) close(socket_);
    socket_ = -1;
    reply_ = {};
    recovering_ = false;
    failure_ =
        "Linux privacy guard disconnected; local protection is unavailable";
    // Only the guard can confirm restoration of saved gamma ramps.
  }
  bool Send(LinuxPrivacyCommand command) {
    if (socket_ < 0) return false;
    if (send(socket_, &command, sizeof(command), MSG_NOSIGNAL) ==
        sizeof(command))
      return true;
    if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) LostGuard();
    return false;
  }
  void ReadReplies() {
    if (socket_ < 0) return;
    for (;;) {
      LinuxPrivacyReply next;
      const auto bytes = recv(socket_, &next, sizeof(next), 0);
      if (bytes < 0 &&
          (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
        return;
      if (bytes != sizeof(next)) {
        LostGuard();
        return;
      }
      next.capability_reason[sizeof(next.capability_reason) - 1] = '\0';
      next.failure[sizeof(next.failure) - 1] = '\0';
      discovered_ = true;
      // Ignore queued capability/heartbeat replies from before this enable.
      // A matching generation can also acknowledge watchdog-driven recovery.
      if (next.generation != generation_) continue;
      reply_ = next;
      last_reply_ = Clock::now();
      emergency_ = emergency_ || next.emergency;
      if (next.failure[0]) failure_ = next.failure;
      recovered_ = next.recovered;
      if (next.recovered) {
        recovering_ = false;
        engaged_ = false;
      }
    }
  }

  LinuxPrivacyDisplay& display_;
  bool display_off_ = false;
  bool isolated_ = false;
  Clock::time_point deadline_{};
  int wake_ = -1;
  int socket_ = -1;
  pid_t child_ = -1;
  LinuxPrivacyReply reply_;
  uint64_t generation_ = 0;
  bool engaged_ = false;
  bool discovered_ = false;
  bool recovering_ = false;
  bool recovered_ = true;
  bool emergency_ = false;
  std::string failure_;
  Clock::time_point last_heartbeat_{};
  Clock::time_point last_reply_{};
};
}  // namespace

std::unique_ptr<PrivacyBackend> CreateLinuxPrivacyBackend(LinuxPrivacyDisplay& display) {
  return std::make_unique<LinuxPrivacyBackend>(display);
}
}  // namespace crossdesk

#endif
