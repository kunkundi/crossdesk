#include "id_session_router.h"

#include <algorithm>

#include "rd_log.h"
#include "device_registration.h"
#include "runtime/gui_runtime.h"

namespace crossdesk {
using Json = nlohmann::json;

namespace {
// The signaling worker never waits for GUI preparation. The host tick
// resolves expired requests even when the desktop is unresponsive.
constexpr auto kGuiPrepareTimeout = std::chrono::milliseconds(800);
}  // namespace

void IdSessionRouter::Report(uint64_t epoch, MiniRtcSessionEvent event) {
  if (auto registration = runtime_.registration_.load()) registration->Report(epoch, event);
}

bool IdSessionRouter::HasSessions() const {
  std::lock_guard lock(mutex_);
  return !routes_.empty();
}

bool IdSessionRouter::HasGuiSessions() const {
  std::lock_guard lock(mutex_);
  return std::any_of(routes_.begin(), routes_.end(),
                     [](const auto& entry) { return entry.second.state != State::Host; });
}

bool IdSessionRouter::OwnsHost(const std::string& id, uint64_t epoch) const {
  std::lock_guard lock(mutex_);
  const auto it = routes_.find(id);
  return it != routes_.end() && it->second.state == State::Host && it->second.epoch == epoch;
}

void IdSessionRouter::CloseHost(const std::string& id, uint64_t epoch, bool aborted) {
  std::lock_guard lock(mutex_);
  const auto it = routes_.find(id);
  if (it != routes_.end() && it->second.state == State::Host && it->second.epoch == epoch) {
    Report(epoch, aborted ? MiniRtcSessionAborted : MiniRtcSessionClosed);
    routes_.erase(it);
  }
}

void IdSessionRouter::ObserveHost(const std::string& id, uint64_t epoch, MiniRtcSessionEvent event) {
  std::lock_guard lock(mutex_);
  const auto it = routes_.find(id);
  if (it != routes_.end() && it->second.state == State::Host && it->second.epoch == epoch)
    Report(epoch, event);
}

int IdSessionRouter::SendHost(const std::string& id, uint64_t epoch, const char* data, size_t size) {
  std::lock_guard lock(mutex_);
  const auto it = routes_.find(id);
  if (it == routes_.end() || it->second.state != State::Host || it->second.epoch != epoch) return -1;
  return runtime_.SendRegistrationMessage(data, size);
}

std::vector<IdSessionRouter::Event> IdSessionRouter::TakeEvents() {
  std::vector<Event> result;
  std::lock_guard lock(mutex_);
  // A completed prepare can leave a stale deadline. At worst it causes one
  // extra scan, without polling all established sessions on every UI tick.
  if (const auto now = Clock::now(); now >= next_deadline_) {
    next_deadline_ = Clock::time_point::max();
    for (auto& [id, route] : routes_) {
      if (route.state != State::Preparing) continue;
      if (now >= route.deadline) FallBackLocked(id, route, "timeout");
      else next_deadline_ = std::min(next_deadline_, route.deadline);
    }
  }
  result.swap(events_);
  return result;
}

void IdSessionRouter::Announce() {
  if (!runtime_.frontend_supports_endpoint_ || !runtime_.local_host_->Connected()) return;
  std::lock_guard lock(mutex_);
  const auto pipe = runtime_.local_host_->Generation();
  if (!attachment_ || pipe_ != pipe) {
    if (attachment_) DropGuiRoutesLocked();
    pipe_ = pipe;
    attachment_ = ++next_attachment_;
    ready_device_.clear();
  }
  runtime_.local_host_->EnableDataPipe(pipe);
  runtime_.local_host_->Send(
      {{"op", "rtc_available"}, {"attachment", attachment_}, {"data_attachment", pipe}}, pipe);
}

bool IdSessionRouter::SendGuiLocked(const EndpointInput& input, uint64_t previous) {
  // Only the GUI boundary needs the version-2 IPC envelope. Host-owned
  // sessions pass the original MiniRTC payload straight to their endpoint.
  Json signal;
  if (input.type == MiniRtcSessionMessage) {
    signal = Json::parse(input.data, nullptr, false);
    if (!signal.is_object()) return false;
  } else {
    const bool start = input.type == MiniRtcSessionStart;
    signal = {{"type", start ? "start" : "end"}, {"remote_user_id", input.id},
              {"transmission_id", input.device}};
    if (start) signal["ice"] = Json::parse(input.data);
  }
  Json frame{{"op", "rtc_input"}, {"id", input.id}, {"epoch", input.epoch},
             {"attachment", attachment_}, {"signal", std::move(signal)}};
  if (previous) frame["previous_epoch"] = previous;
  return runtime_.local_host_->Send(frame, pipe_);
}

void IdSessionRouter::AbortPrepareLocked(const std::string& id, uint64_t epoch) {
  auto& channel = *runtime_.local_host_;
  if (!channel.Send({{"op", "rtc_abort"}, {"id", id}, {"epoch", epoch},
                     {"attachment", attachment_}}, pipe_) && channel.Generation() == pipe_)
    channel.Reconnect();
}

void IdSessionRouter::FallBackLocked(const std::string& id, RouteEntry& route, const char* reason) {
  if (route.state != State::Preparing) return;
  if (attachment_) AbortPrepareLocked(id, route.epoch);
  route.state = State::Host;
  for (auto& input : route.pending) events_.emplace_back(std::move(input));
  route.pending.clear();
  LOG_INFO("ID admission owner=host epoch={} fallback={}", route.epoch, reason);
}

void IdSessionRouter::PreparedLocked(const std::string& id, RouteEntry& route) {
  if (Clock::now() >= route.deadline) return FallBackLocked(id, route, "timeout");
  if (!SendGuiLocked(route.pending.front()))
    return FallBackLocked(id, route, "start_failed");
  // Once start has been queued only the GUI may negotiate this generation.
  route.state = State::Gui;
  for (size_t i = 1; i < route.pending.size(); ++i) {
    if (!SendGuiLocked(route.pending[i])) {
      if (runtime_.local_host_->Generation() == pipe_) runtime_.local_host_->Reconnect();
      break;
    }
  }
  route.pending.clear();
  LOG_INFO("ID admission owner=gui epoch={}", route.epoch);
}

bool IdSessionRouter::Route(const MiniRtcSessionSignal& input) {
  EndpointInput signal{input.remote_id, input.session_id, input.type, input.local_id,
                       std::string(input.data ? input.data : "", input.size)};
  const auto& id = signal.id;
  const auto& device = signal.device;
  const auto epoch = input.session_id;

  std::lock_guard lock(mutex_);
  auto& channel = *runtime_.local_host_;
  auto it = routes_.find(id);
  if (input.type == MiniRtcSessionStart) {
    if (it == routes_.end() && runtime_.UpdateMaintenanceActive()) return false;
    if (it != routes_.end() && it->second.state == State::Gui) {
      // A rejoin replaces the GUI's previous generation in place.
      if (!SendGuiLocked(signal, it->second.epoch)) {
        if (channel.Generation() == pipe_) channel.Reconnect();
        return false;
      }
      it->second.epoch = epoch;
      LOG_INFO("ID admission owner=gui epoch={}", epoch);
      return true;
    }
    const bool host = it != routes_.end() && it->second.state == State::Host;
    if (it != routes_.end() && it->second.state == State::Preparing)
      AbortPrepareLocked(id, it->second.epoch);
    auto& route = routes_.insert_or_assign(id, RouteEntry{epoch, State::Host, device}).first->second;
    if (!host && !resetting_ && attachment_ && ready_device_ == device && channel.Connected() &&
        channel.Send({{"op", "rtc_prepare"}, {"id", id}, {"attachment", attachment_}, {"epoch", epoch}},
                     pipe_)) {
      route.state = State::Preparing;
      route.deadline = Clock::now() + kGuiPrepareTimeout;
      next_deadline_ = std::min(next_deadline_, route.deadline);
      route.pending_bytes = input.size;
      route.pending.push_back(std::move(signal));
      return true;
    }
    LOG_INFO("ID admission owner=host epoch={}", epoch);
  } else {
    if (it == routes_.end() || it->second.device != device || it->second.epoch != epoch) return false;
    auto& route = it->second;
    if (route.state == State::Preparing) {
      if (input.type == MiniRtcSessionEnd) {
        AbortPrepareLocked(id, epoch);
        Report(epoch, MiniRtcSessionClosed);
        routes_.erase(it);
        return true;
      }
      // Preserve order without an unbounded queue of early candidates.
      route.pending_bytes += input.size;
      if (Clock::now() < route.deadline && route.pending.size() < 64 &&
          route.pending_bytes <= 1024 * 1024) {
        route.pending.push_back(std::move(signal));
        return true;
      }
      FallBackLocked(id, route, "prepare_limit");
    } else if (route.state == State::Gui) {
      if (SendGuiLocked(signal)) return true;
      if (channel.Generation() == pipe_) channel.Reconnect();
      return false;
    }
  }
  events_.emplace_back(std::move(signal));
  return true;
}

void IdSessionRouter::DetachGui(bool notify_gui) {
  std::lock_guard lock(mutex_);
  if (notify_gui && attachment_)
    runtime_.local_host_->Send({{"op", "rtc_reset"}, {"attachment", attachment_}}, pipe_);
  DropGuiRoutesLocked();
  resetting_ = false;
}

void IdSessionRouter::DropGuiRoutesLocked() {
  ready_device_.clear();
  attachment_ = pipe_ = 0;
  for (auto it = routes_.begin(); it != routes_.end();) {
    auto& [id, route] = *it;
    if (route.state == State::Preparing) FallBackLocked(id, route, "detached");
    if (route.state == State::Gui) {
      if (!resetting_) Report(route.epoch, MiniRtcSessionAborted);
      it = routes_.erase(it);
    } else {
      ++it;
    }
  }
}

void IdSessionRouter::Reset() {
  std::lock_guard lock(mutex_);
  routes_.clear();
  next_deadline_ = Clock::time_point::max();
  events_.clear();
  ready_device_.clear();
  attachment_ = pipe_ = 0;
  resetting_ = false;
}

void IdSessionRouter::RegistrationClosed() {
  std::lock_guard lock(mutex_);
  events_.emplace_back(std::monostate{});
  routes_.clear();
  next_deadline_ = Clock::time_point::max();
  ready_device_.clear();
  resetting_ = true;
  runtime_.endpoint_reset_requested_ = true;
}

void IdSessionRouter::HandleGui(const Json& message) {
  const auto op = message.value("op", "");
  std::unique_lock lock(mutex_);
  if (!attachment_ || message.value("attachment", uint64_t{}) != attachment_ ||
      pipe_ != runtime_.local_host_->Generation() || resetting_)
    return;
  if (op == "rtc_ready") {
    const auto identity = runtime_.settings_.ActiveIdentity();
    const auto device = identity.substr(0, identity.find('@'));
    if (!device.empty() && message.value("device", "") == device) ready_device_ = device;
    return;
  }
  if (op == "rtc_reset") {
    lock.unlock();
    DetachGui(false);
    Announce();
    return;
  }
  const auto id = message.value("id", "");
  const auto it = routes_.find(id);
  const auto epoch = message.value("epoch", uint64_t{});
  if (it == routes_.end() || it->second.epoch != epoch ||
      it->second.state == State::Host)
    return;
  if (it->second.state == State::Preparing) {
    if (op == "rtc_prepared") PreparedLocked(id, it->second);
    else if (op == "rtc_abort") FallBackLocked(id, it->second, "declined");
  } else if (op == "rtc_state" && it->second.state == State::Gui) {
    const auto event = message.find("event");
    if (event != message.end() && event->is_number_integer() &&
        *event >= static_cast<int>(MiniRtcSessionConnected) &&
        *event <= static_cast<int>(MiniRtcSessionRelay))
      Report(epoch, static_cast<MiniRtcSessionEvent>(event->get<int>()));
  } else if (op == "rtc_end" && it->second.state == State::Gui) {
    Report(epoch, message.value("aborted", false) ? MiniRtcSessionAborted : MiniRtcSessionClosed);
    runtime_.local_host_->ReportPayload(id, epoch, "gui");
    routes_.erase(it);
  } else if (op == "rtc_output" && it->second.state == State::Gui) {
    const auto& signal = message.at("signal");
    if (GuiRuntime::SignalRecipient(signal, it->second.device) != id) return;
    const auto wire = signal.dump();
    if (runtime_.SendRegistrationMessage(wire.data(), wire.size()) != 0 &&
        (signal.value("type", "") == "offer" || signal.value("type", "") == "disconnect_peer"))
      runtime_.local_host_->Send(
          {{"op", "rtc_input"},
           {"attachment", attachment_},
           {"id", id},
           {"epoch", epoch},
           {"signal",
            {{"type", "end"}, {"remote_user_id", id}, {"transmission_id", it->second.device}}}},
          pipe_);
  }
}
}  // namespace crossdesk
