#include "id_session_router.h"

#include <algorithm>

#include "rd_log.h"
#include "session_signaling.h"
#include "runtime/gui_runtime.h"

namespace crossdesk {
using Json = nlohmann::json;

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

void IdSessionRouter::CloseHost(const std::string& id, uint64_t epoch) {
  std::lock_guard lock(mutex_);
  const auto it = routes_.find(id);
  if (it != routes_.end() && it->second.state == State::Host && it->second.epoch == epoch) {
    it->second.binding->Observe(MiniRtcSessionClosed);
    routes_.erase(it);
  }
}

void IdSessionRouter::ObserveHost(const std::string& id, uint64_t epoch, MiniRtcSessionEvent event) {
  std::lock_guard lock(mutex_);
  const auto it = routes_.find(id);
  if (it != routes_.end() && it->second.state == State::Host && it->second.epoch == epoch)
    it->second.binding->Observe(event);
}

int IdSessionRouter::SendHost(const std::string& id, uint64_t epoch, const char* data, size_t size) {
  std::lock_guard lock(mutex_);
  const auto it = routes_.find(id);
  if (it == routes_.end() || it->second.state != State::Host || it->second.epoch != epoch) return -1;
  return runtime_.SendRegistrationMessage(data, size);
}

std::deque<IdSessionRouter::Event> IdSessionRouter::TakeEvents() {
  std::deque<Event> result;
  std::lock_guard lock(mutex_);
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
    attachment_ = ++next_epoch_;
    ready_device_.clear();
  }
  runtime_.local_host_->EnableDataPipe(pipe);
  runtime_.local_host_->Send(
      {{"op", "rtc_available"}, {"attachment", attachment_}, {"data_attachment", pipe}}, pipe);
}

bool IdSessionRouter::Admit(const minirtc::SessionNegotiation& setup,
                            const std::shared_ptr<minirtc::SignalingSession>& binding) {
  if (!binding) return false;
  return Dispatch(setup.remote,
                  {{"type", "start"},
                   {"transmission_id", setup.transmission},
                   {"remote_user_id", setup.remote},
                   {"ice", setup.ice}},
                  binding);
}

bool IdSessionRouter::Route(const std::string& id, Json signal) {
  return Dispatch(id, std::move(signal), {});
}

bool IdSessionRouter::Dispatch(const std::string& id, Json signal,
                               const std::shared_ptr<minirtc::SignalingSession>& admission) {
  if (id.empty() || id.size() > 128) return false;
  const bool join = bool(admission);
  const auto device = signal.value("transmission_id", "");
  auto& channel = *runtime_.local_host_;
  std::unique_lock lock(mutex_);
  const auto registration = registration_generation_;
  const auto attachment = attachment_;
  const auto pipe = pipe_;
  auto it = routes_.find(id);
  if (!join && (it == routes_.end() || it->second.device != device)) return false;
  if (join && it == routes_.end() && !resetting_ && attachment && ready_device_ == device &&
      channel.Connected() && channel.Generation() == pipe) {
    const auto epoch = ++next_epoch_;
    routes_.emplace(id, RouteEntry{epoch, attachment, State::Preparing, device, {}});
    Json prepare{{"op", "rtc_prepare"}, {"id", id}, {"attachment", attachment}, {"epoch", epoch}};
    if (channel.Send(prepare, pipe)) {
      changed_.wait_for(lock, std::chrono::seconds(1), [&] {
        const auto r = routes_.find(id);
        return resetting_ || r == routes_.end() || r->second.epoch != epoch ||
               r->second.state == State::Prepared;
      });
    }
    if (registration != registration_generation_) return false;
    it = routes_.find(id);
    if (it != routes_.end() && it->second.epoch != epoch) return false;
    if (it != routes_.end() && (it->second.state != State::Prepared || attachment_ != attachment)) {
      routes_.erase(it);
      it = routes_.end();
      prepare["op"] = "rtc_abort";
      if (!channel.Send(prepare, pipe) && channel.Generation() == pipe) channel.Reconnect();
    }
  }
  if (it != routes_.end() && it->second.state != State::Host) {
    if (it->second.attachment != attachment || it->second.state == State::Preparing ||
        (!join && it->second.state != State::Gui))
      return false;
    const auto previous = it->second.epoch;
    const bool first = it->second.state == State::Prepared;
    const auto epoch = join && !first ? ++next_epoch_ : previous;
    Json frame{{"op", "rtc_input"},
               {"id", id},
               {"epoch", epoch},
               {"attachment", attachment},
               {"signal", signal}};
    if (previous != epoch) frame["previous_epoch"] = previous;
    if (channel.Send(frame, pipe)) {
      if (join) {
        admission->Activate();
        it->second = {epoch, attachment, State::Gui, device, admission};
        LOG_INFO("ID admission owner=gui epoch={}", epoch);
      }
      return true;
    }
    if (!first) {
      if (channel.Generation() == pipe) channel.Reconnect();
      return false;  // Already committed. A failed send cannot create another owner.
    }
    if (!channel.Send({{"op", "rtc_abort"}, {"id", id}, {"epoch", epoch}, {"attachment", attachment}},
                      pipe) &&
        channel.Generation() == pipe)
      channel.Reconnect();
    routes_.erase(it);
  }
  if (join) {
    admission->Activate();
    it =
        routes_.insert_or_assign(id, RouteEntry{++next_epoch_, 0, State::Host, device, admission}).first;
  }
  events_.emplace_back(EndpointInput{id, it->second.epoch, std::move(signal)});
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
  std::erase_if(routes_, [&](const auto& entry) {
    const auto& [id, route] = entry;
    if (route.state == State::Host) return false;
    if (route.state == State::Gui && !resetting_) {
      route.binding->Disconnect();
      route.binding->Observe(MiniRtcSessionClosed);
    }
    return true;
  });
  changed_.notify_all();
}

void IdSessionRouter::Reset() {
  std::lock_guard lock(mutex_);
  ++registration_generation_;
  routes_.clear();
  events_.clear();
  ready_device_.clear();
  attachment_ = pipe_ = 0;
  resetting_ = false;
  changed_.notify_all();
}

void IdSessionRouter::RegistrationClosed() {
  std::lock_guard lock(mutex_);
  events_.emplace_back(std::monostate{});
  ++registration_generation_;
  routes_.clear();
  ready_device_.clear();
  resetting_ = true;
  runtime_.endpoint_reset_requested_ = true;
  changed_.notify_all();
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
  if (it == routes_.end() || it->second.epoch != epoch || it->second.attachment != attachment_ ||
      it->second.state == State::Host)
    return;
  if (op == "rtc_prepared" && it->second.state == State::Preparing) {
    it->second.state = State::Prepared;
    changed_.notify_all();
  } else if (op == "rtc_state" && it->second.state == State::Gui) {
    const auto event = message.find("event");
    if (event != message.end() && event->is_number_integer() &&
        *event >= static_cast<int>(MiniRtcSessionConnected) &&
        *event <= static_cast<int>(MiniRtcSessionRelay))
      it->second.binding->Observe(static_cast<MiniRtcSessionEvent>(event->get<int>()));
  } else if (op == "rtc_end" && it->second.state == State::Gui) {
    it->second.binding->Observe(MiniRtcSessionClosed);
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
