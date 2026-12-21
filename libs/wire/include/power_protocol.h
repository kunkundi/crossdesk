/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-21
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _POWER_PROTOCOL_H_
#define _POWER_PROTOCOL_H_

#include <algorithm>
#include <initializer_list>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <string_view>

// Shared, versioned wire contract. Keep in sync with
// crossdesk-server/src/power_protocol.h.
namespace crossdesk::power {
using Json = nlohmann::json;

inline bool Hex(const std::string &s, size_t length = 64) {
  return s.size() == length &&
         s.find_first_not_of("0123456789abcdef") == std::string::npos;
}
inline bool Device(const std::string &s) {
  return s.size() == 9 &&
         s.find_first_not_of("0123456789") == std::string::npos;
}
inline bool Action(const std::string &s) {
  return s == "shutdown" || s == "reboot";
}
inline std::string Field(const Json &j, const char *name) {
  const auto it = j.find(name);
  return it != j.end() && it->is_string() ? it->get<std::string>()
                                          : std::string{};
}
inline bool Version(const Json &j, const char *key = "v") {
  const auto it = j.find(key);
  return it != j.end() && it->is_number_unsigned() && *it == 1;
}
inline bool Exact(const Json &j, std::initializer_list<const char *> extras) {
  if (!j.is_object() || j.size() != extras.size() + 4 ||
      Field(j, "type") != "power" || !Version(j) ||
      !Hex(Field(j, "request_id")) || Field(j, "op").empty())
    return false;
  for (auto k : extras)
    if (!j.contains(k))
      return false;
  for (auto &[k, v] : j.items()) {
    if (k == "v")
      continue;
    if (k == "retry_after" && v.is_number_unsigned() && v <= 86400)
      continue;
    if (!v.is_string() ||
        v.get_ref<const std::string &>().find('\0') != std::string::npos)
      return false;
  }
  return true;
}
// Flat objects only. Reject duplicate fields before the JSON parser collapses
// them.
inline Json Parse(std::string_view wire) {
  if (wire.empty() || wire.size() > 4096)
    return nullptr;
  bool valid = true;
  std::set<std::string> keys;
  auto j = Json::parse(
      wire.begin(), wire.end(),
      [&](int depth, Json::parse_event_t event, Json &value) {
        if (depth > 1 || event == Json::parse_event_t::array_start ||
            (depth && event == Json::parse_event_t::object_start) ||
            (event == Json::parse_event_t::key &&
             !keys.insert(value.get<std::string>()).second))
          valid = false;
        return valid;
      },
      false);
  return valid && j.is_object() && Field(j, "type") == "power" && Version(j) &&
                 Hex(Field(j, "request_id"))
             ? j
             : Json(nullptr);
}
inline Json Frame(const std::string &op, const std::string &request,
                  const std::string &route = {}) {
  Json j = {{"type", "power"}, {"op", op}, {"v", 1u}, {"request_id", request}};
  if (!route.empty())
    j["route_id"] = route;
  return j;
}
inline Json Error(const std::string &request, const std::string &code,
                  int retry = 0) {
  auto j = Frame("error", request);
  j["code"] = code;
  if (retry > 0)
    j["retry_after"] = static_cast<unsigned>(std::min(86400, retry));
  return j;
}
inline bool Opening(const Json &j, bool lan, bool prepare,
                    bool resolve = false) {
  const auto expected = resolve ? (prepare ? "resolving" : "resolve")
                                : (prepare ? "prepare" : "open");
  if (Field(j, "op") != expected ||
      !Exact(j, {"route", "channel", "source", "target", "source_key",
                 "target_key", "action", "intent_sig",
                 prepare ? "route_id" : "password"}))
    return false;
  const auto a = Field(j, "source"), b = Field(j, "target");
  return Field(j, "route") == (lan ? "lan" : "id") &&
         (lan ? (a.empty() && b.empty())
              : (Device(a) && Device(b) && a != b)) &&
         Hex(Field(j, "channel")) && Hex(Field(j, "source_key")) &&
         (resolve ? Field(j, "target_key").empty()
                  : Hex(Field(j, "target_key"))) &&
         j.at("source_key") != j.at("target_key") &&
         Action(Field(j, "action")) && Hex(Field(j, "intent_sig"), 128) &&
         (prepare ? Hex(Field(j, "route_id"))
                  : (!Field(j, "password").empty() &&
                     Field(j, "password").size() <= 256 &&
                     Field(j, "password").rfind("invite:", 0) != 0));
}
inline bool Initial(const Json &j, bool lan) {
  return Opening(j, lan, false, Field(j, "op") == "resolve");
}
// Only the authenticated password verifier can supply the target key. A
// resolution is never a power command. A fresh, key-bound signature is
// required.
inline Json Resolved(const Json &pending) {
  auto j = Frame("resolved", pending.at("request_id"), pending.at("route_id"));
  j["target_key"] = pending.at("target_key");
  return j;
}
inline bool Authorize(Json &pending, const Json &reply, bool lan) {
  if (Field(pending, "op") != "resolving" ||
      Field(reply, "op") != "authorize" ||
      !Exact(reply, {"route_id", "intent_sig"}) ||
      Field(reply, "request_id") != Field(pending, "request_id") ||
      Field(reply, "route_id") != Field(pending, "route_id"))
    return false;
  pending["op"] = "prepare";
  pending["intent_sig"] = reply.at("intent_sig");
  return Opening(pending, lan, true);
}
inline Json Intent(const std::string &request, bool lan,
                   const std::string &channel, const std::string &source,
                   const std::string &target, const std::string &source_key,
                   const std::string &target_key, const std::string &action) {
  auto j = Frame("open", request);
  j.update(Json{{"route", lan ? "lan" : "id"},
                {"channel", channel},
                {"source", lan ? "" : source},
                {"target", lan ? "" : target},
                {"source_key", source_key},
                {"target_key", target_key},
                {"action", action}});
  return j;
}
inline std::string Transcript(const Json &intent, const std::string &domain,
                              const std::string &route = {},
                              const std::string &nonce = {},
                              const std::string &state = {},
                              const std::string &code = {}) {
  auto j = Json::array({"crossdesk.power." + domain + ".v1", 1});
  for (auto k : {"route", "channel", "source", "target", "source_key",
                 "target_key", "request_id", "action"})
    j.push_back(intent.at(k));
  if (domain != "intent") {
    j.push_back(route);
    j.push_back(nonce);
  }
  if (domain == "result") {
    j.push_back(state);
    j.push_back(code);
  }
  return j.dump();
}
inline bool ValidStatus(const Json &j) {
  if (Field(j, "op") != "status" ||
      !Exact(j, {"route_id", "state", "code", "result_sig"}) ||
      !Hex(Field(j, "route_id")) || !Hex(Field(j, "result_sig"), 128))
    return false;
  const auto state = Field(j, "state"), code = Field(j, "code");
  if (state == "accepted" || state == "submitted" || state == "dispatched")
    return code.empty();
  return (state == "rejected" || state == "failed" || state == "unknown") &&
         !code.empty() && code.size() <= 40 &&
         code.find_first_not_of("abcdefghijklmnopqrstuvwxyz_") ==
             std::string::npos;
}
} // namespace crossdesk::power

#endif
