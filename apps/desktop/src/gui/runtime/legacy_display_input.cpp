#include "runtime/legacy_display_input.h"

#include <nlohmann/json.hpp>
#include <remote_action.h>
#include <stream_names.h>

namespace crossdesk::gui_detail {
namespace {

int SendOrdered(MiniRtcPeerPtr* peer, const std::string& payload) {
  return MiniRtcSendReliableDataFrame(peer, payload.data(), payload.size(), kControlStream);
}

std::string InputRequest(int64_t id, nlohmann::json action) {
  return nlohmann::json{{"type", "automation"}, {"version", 1}, {"id", id},
                        {"method", "input"}, {"arguments", std::move(action)}}.dump();
}

}  // namespace

bool LegacyDisplayInput::Select(MiniRtcPeerPtr* peer, int slot) {
  const auto now = std::chrono::steady_clock::now();
  const auto awaiting = awaiting_.load();
  if (slot == target_ && (awaiting == 0 || now < deadline_)) return awaiting >= 0;
  target_ = slot;
  pending_.clear();
  const auto request = ++sequence_;
  awaiting_ = request;
  deadline_ = now + std::chrono::seconds(2);
  // The legacy host replies after SwitchDisplay has actually succeeded.
  if (SendOrdered(peer, InputRequest(request, {{"type", int(ControlType::display_id)},
                                               {"display_id", slot}})) == 0) return true;
  awaiting_ = -1;
  return false;
}

void LegacyDisplayInput::Acknowledge(int64_t request, bool applied) {
  if (request > 1) awaiting_.compare_exchange_strong(request, applied ? 0 : -1);
}

void LegacyDisplayInput::Flush(MiniRtcPeerPtr* peer) {
  if (!Ready()) return;
  for (const auto& packet : pending_) {
    if (SendOrdered(peer, packet.payload) != 0) {
      awaiting_ = -1;
      break;
    }
  }
  pending_.clear();
}

int LegacyDisplayInput::Send(MiniRtcPeerPtr* peer, const std::string& payload, bool text, bool hover) {
  // A bare text_input is accepted only on the keyboard channel. The host's
  // input RPC accepts it here, preserving ordering with clicks and modifiers.
  const auto message = text ? InputRequest(1, nlohmann::json::parse(payload)) : payload;
  if (Ready()) {
    Flush(peer);
    return Ready() ? SendOrdered(peer, message) : -1;
  }
  if (awaiting_.load() < 0 || std::chrono::steady_clock::now() >= deadline_) return -1;
  if (hover && !pending_.empty() && pending_.back().hover) {
    pending_.back().payload = message;
    return 0;
  }
  if (pending_.size() >= 128) {
    pending_.clear();
    awaiting_ = -1;
    return -1;
  }
  pending_.push_back({message, hover});
  return 0;
}

void LegacyDisplayInput::Reset() {
  awaiting_ = 0;
  pending_.clear();
  target_ = -1;
}

}  // namespace crossdesk::gui_detail
