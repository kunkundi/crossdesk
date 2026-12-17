#include "mobile_windows_unlock.h"

#include "mobile_device_trust.h"
#include "mobile_direct_connection.h"
#include "remote_action.h"
#include "runtime/unlock_exchange.h"

namespace crossdesk::mobile_controller {
namespace {
using json = nlohmann::json;
using unlock::Clock;
using unlock::Step;
}  // namespace

struct WindowsUnlock::Impl {
  std::mutex mutex;
  bool enabled = false, lan = false, hello_sent = false;
  std::string device, route, nonce, target;
  unlock::Offer offer;
  Clock::time_point deadline{};
  Step step = Step::idle;
};

WindowsUnlock::WindowsUnlock() : impl_(std::make_unique<Impl>()) {}
WindowsUnlock::~WindowsUnlock() = default;

void WindowsUnlock::Start(bool enabled, const std::string& server, int port,
                          const std::string& remote) {
  auto& s = *impl_;
  std::lock_guard lock(s.mutex);
  s.enabled = false;
  s.step = Step::idle;
  s.hello_sent = false;
  s.nonce.clear();
  s.target.clear();
  s.offer = {};
  if (!enabled) return;
  s.lan = remote.find(':') != std::string::npos;
  try {
    s.device = json::array({server, port, remote}).dump();
    const bool custom = server != "api.crossdesk.cn" || port != 9099;
    s.route = s.lan ? "" : json::array({"signal", custom, server, port, remote}).dump();
    s.enabled = true;
  } catch (const json::exception&) { /* Invalid endpoint encoding disables unlock only. */ }
}

bool WindowsUnlock::MayHandle(std::string_view data) {
  if (data.size() > 512 * 1024) return false;
  if (data.find("windows_unlock_probe") != data.npos) return true;
  return data.size() <= 2048 &&
         (data.find(unlock::kWindowsType) != data.npos || DeviceTrustIdentity::IsChallenge(data));
}

WindowsUnlock::Response WindowsUnlock::Handle(std::string_view data, const DeviceTrustIdentity& trust,
    const std::string& id, const std::string& name, const DirectConnection& direct) noexcept {
  Response out;
  if (data.empty() || data.size() > 512 * 1024) return out;
  try {
    auto& s = *impl_;
    std::lock_guard lock(s.mutex);
    auto* nonce = s.enabled && s.step == Step::idle ? &s.nonce : nullptr;
    if (auto proof = trust.ChallengeResponse(data, id, name, nonce)) {
      out.consumed = true;
      out.reply = std::move(*proof);
      return out;
    }
    if (!s.enabled || (data.find(unlock::kWindowsType) == data.npos &&
                       data.find("windows_unlock_probe") == data.npos)) return out;
    const auto message = json::parse(data.begin(), data.end());
    if (message.at("type") == static_cast<int>(ControlType::host_infomation)) {
      // The first HostInfo may have preceded the host's connected callback.
      if (!s.hello_sent && s.step == Step::idle && message.value("windows_unlock_probe", false)) {
        s.hello_sent = true;
        out.reply = json{{"type", unlock::kWindowsType}, {"op", "hello"}}.dump();
      }
      return out;  // Still deliver HostInfo to the normal control handler.
    }
    if (data.size() > 2048 || message.at("type") != unlock::kWindowsType) return out;
    out.consumed = true;
    if (s.nonce.empty() || message.at("nonce") != s.nonce) return out;
    const auto& signature = message.at("signature").get_ref<const std::string&>();
    if (message.at("op") == "offer" && s.step == Step::idle) {
      unlock::Offer offer{s.nonce, message.at("host"), message.at("recipient"), message.at("account")};
      offer.allow_blank = message.value("blank_password", false);
      if (offer.IsLinux() || !offer.ValidAccount() || offer.recipient.size() != 64 ||
          offer.recipient.find_first_not_of("0123456789abcdef") != std::string::npos) return out;
      if (s.lan) {
        auto binding = direct.UnlockChannelBinding();
        if (binding.empty()) return out;
        s.route = json::array({"lan", binding}).dump();
      }
      if (!DeviceTrustIdentity::VerifySignature(offer.host_key, offer.Transcript(s.route), signature))
        return out;
      s.target = unlock::VaultTarget(offer, s.device);
      s.offer = std::move(offer);
      s.deadline = Clock::now() + std::chrono::minutes(2);
      s.step = Step::prompt;
      out.event = "offer";
      out.allow_blank = s.offer.allow_blank;
    } else if (message.at("op") == "result" && (s.step == Step::prompt || s.step == Step::submitted)) {
      const auto& status = message.at("status").get_ref<const std::string&>();
      if (status != "expired" && (s.step != Step::submitted ||
          (status != "accepted" && status != "rejected"))) return out;
      if (!DeviceTrustIdentity::VerifySignature(s.offer.host_key, s.offer.Receipt(status), signature))
        return out;
      s.step = Step::done;
      out.event = Clock::now() < s.deadline ? status : "expired";
    }
    out.target = s.target;
  } catch (const std::exception&) { /* Ignore malformed or obsolete control messages. */ }
  return out;
}

std::string WindowsUnlock::Submit(const std::string& target, std::string_view password,
                                  bool blank) noexcept {
  try {
    auto& s = *impl_;
    std::lock_guard lock(s.mutex);
    if (s.step != Step::prompt || s.target != target || Clock::now() >= s.deadline ||
        password.size() > 1024) return {};
    unlock::Password value;
    value.text.assign(password);
    value.blank = blank;
    auto packet = unlock::Seal(s.offer, s.route, value);
    packet.update(json{{"type", unlock::kWindowsType}, {"op", "submit"}, {"nonce", s.nonce}});
    s.step = Step::submitted;
    s.deadline = Clock::now() + std::chrono::seconds(35);
    return packet.dump();
  } catch (const std::exception&) { return {}; }
}
}  // namespace crossdesk::mobile_controller
