#include "mobile_wake.h"

#include <ctime>
#include <nlohmann/json.hpp>

#include "lan_identity.h"
#include "mobile_device_trust.h"
#include "wake_on_lan.h"

namespace crossdesk::mobile_controller {
namespace {
using namespace std::chrono_literals;
using Json = nlohmann::json;
bool Device(const std::string& id) {
  return id.size() == 9 && id.find_first_not_of("0123456789") == id.npos;
}
}  // namespace

std::string MobileWake::Offer(std::string_view packet) {
  if (packet.find("\"wake_on_lan\"") == packet.npos) return {};
  try {
    const auto message = Json::parse(packet.begin(), packet.end());
    const auto& info = message.at("host_info").at("wake_on_lan");
    const auto ep = wol::Parse(info.at("mac"), info.at("ip"));
    if (ep) return Json{{"mac", ep->mac}, {"ip", ep->ipv4}}.dump();
  } catch (const Json::exception&) {
  }
  return {};
}

void MobileWake::Receive(std::string_view packet) {
  const auto message = Json::parse(packet.begin(), packet.end(), nullptr, false);
  std::lock_guard lock(mutex_);
  if (!request_.empty() && message.contains("request_id") && message.at("request_id") == request_ &&
      message.contains("status") && message.at("status").is_string() && response_.empty())
    response_ = message.at("status").get<std::string>();
}

std::string MobileWake::Run(std::string_view packet, const std::string& self,
                            const DeviceTrustIdentity* identity, const Send& send) {
  Json result = {{"busy", false}, {"ready", false}, {"saved", false}, {"token", 0}};
  auto status = [&](const char* text, bool busy = false) {
    result["status"] = text;
    result["busy"] = busy;
    return result.dump();
  };
  constexpr auto invalid = "请检查 MAC、IPv4 和设备 ID。";
  constexpr auto unavailable = "代理不可用，请检查授权和服务端版本。";
  constexpr auto failed = "无法发送，请检查网卡和所在子网。";
  try {
    const auto command = Json::parse(packet.begin(), packet.end());
    const auto token = command.at("token").get<int64_t>();
    result["token"] = token;
    const auto now = Clock::now();
    const auto target = command.at("id").get<std::string>();
    const auto op = command.at("action").get<std::string>();
    if (op != "poll") {
      if (op != "save" && op != "start") return status(invalid);
      const auto proxy = command.value("proxy", "");
      const auto mac = command.value("mac", ""), ip = command.value("ip", "");
      const auto ep = wol::Parse(mac, ip);
      const bool direct = target.find(':') != std::string::npos;
      if ((!Device(target) && !direct) || target == self ||
          (!proxy.empty() && (!Device(proxy) || direct || proxy == self || proxy == target)) ||
          (!ep && (proxy.empty() || !mac.empty() || !ip.empty())))
        return status(invalid);
      if (direct) {
        const auto address = lan::ParseDialEndpoint(target, 52888);
        host_ = address.host;
        port_ = address.port;
      } else
        host_.clear();
      result["mac"] = ep ? ep->mac : "";
      result["ip"] = ep ? ep->ipv4 : "";
      result["proxy"] = proxy;
      result["saved"] = true;
      if (op == "save") return status("");
      token_ = token;
      target_ = target;
      controller_ = proxy.empty() ? "" : self;
      started_ = next_probe_ = now;
      sending_ = true;
      {
        std::lock_guard lock(mutex_);
        request_.clear();
        response_.clear();
      }
      // A dismissed dialog can leave a single asynchronous probe finishing.
      // Avoid waiting for a DNS resolver on the RTC queue.
      if (job_.valid() && job_.wait_for(0ms) != std::future_status::ready)
        return status(failed);
      job_ = {};
      if (proxy.empty()) {
        job_ = std::async(std::launch::async, wol::Send, *ep);
      } else {
        if (!identity || !Device(self)) return status(unavailable);
        const auto request = lan::RandomHex(32);
        const auto expires = std::time(nullptr) + 30;
        const auto transcript =
            Json::array({"crossdesk.wake.v1", self, proxy, target, request, expires}).dump();
        const Json wire = {{"type", "wake_device"}, {"proxy", proxy},
                           {"target", target},      {"request_id", request},
                           {"expires_at", expires}, {"signature", identity->Sign(transcript)}};
        {
          std::lock_guard lock(mutex_);
          request_ = request;
        }
        if (!send(wire.dump())) return status(unavailable);
      }
    }
    if (token != token_ || target != target_ || (!controller_.empty() && controller_ != self))
      return status(unavailable);
    if (now - started_ >= 120s) return status("等待超时，请检查电源和网络唤醒设置。");
    if (sending_) {
      if (job_.valid()) {
        if (job_.wait_for(0ms) == std::future_status::ready) {
          if (!job_.get()) return status(failed);
          sending_ = false;
        }
      } else {
        std::lock_guard lock(mutex_);
        if (!response_.empty()) {
          if (response_ != "packet_sent")
            return status(response_ == "failed" ? failed : unavailable);
          sending_ = false;
        }
      }
      if (sending_ && now - started_ >= 15s) return status(unavailable);
      if (sending_) return status("正在发送唤醒请求…", true);
    }
    bool ready = false;
    if (host_.empty()) {
      ready = op == "poll" && command.value("online", false);
    } else if (job_.valid()) {
      if (job_.wait_for(0ms) == std::future_status::ready) ready = job_.get();
    } else if (now >= next_probe_) {
      next_probe_ = now + 3s;
      job_ = std::async(std::launch::async, wol::Reachable, host_, port_);
    }
    result["ready"] = ready;
    return ready ? status("在线") : status("已发送唤醒包，等待设备上线…", true);
  } catch (const Json::exception&) {
    return status(invalid);
  } catch (const std::exception&) {
    return status(failed);
  }
}
}  // namespace crossdesk::mobile_controller
