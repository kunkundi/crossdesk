/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-22
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _POWER_EXCHANGE_H_
#define _POWER_EXCHANGE_H_

#include "power_protocol.h"

namespace crossdesk::power {
// A client-side one-shot exchange. The caller owns the transport lifetime and
// deadline. Passwords are never part of the retained transcript.
struct Exchange {
  Json intent;
  std::string route, nonce, state = "preparing", code;
  bool Committed() const { return !nonce.empty(); }
  bool Pending() const {
    return state == "preparing" || state == "committing" || state == "accepted";
  }

  template <class Identity>
  Json Open(const Identity& identity, std::string password) {
    const bool resolve = Field(intent, "target_key").empty();
    intent["intent_sig"] =
        identity.Sign(Transcript(intent, resolve ? "resolve" : "intent"));
    auto j = intent;
    if (resolve) j["op"] = "resolve";
    j["password"] = std::move(password);
    return j;
  }

  template <class Identity, class Send, class Confirm>
  void Receive(const Identity& identity, const Json& j, Send send,
               Confirm confirm) {
    if (!Pending() || Field(j, "request_id") != Field(intent, "request_id"))
      return;
    const auto op = Field(j, "op"), id = Field(j, "route_id");
    if (op == "error" &&
        (Exact(j, {"code"}) || Exact(j, {"code", "retry_after"}))) {
      code = Committed() ? "unknown" : Field(j, "code");
      state = Committed() ? "unknown" : "rejected";
      return;
    }
    if (!Hex(id) || (!route.empty() && id != route)) return;
    const auto key = Field(intent, "target_key");
    if (key.empty()) {
      const auto target = Field(j, "target_key");
      if (op != "resolved" || !route.empty() ||
          !Exact(j, {"route_id", "target_key"}) || !Hex(target) ||
          target == Field(intent, "source_key"))
        return;
      route = id;
      intent["target_key"] = target;
      intent["intent_sig"] = identity.Sign(Transcript(intent, "intent"));
      auto auth = Frame("authorize", intent.at("request_id"), id);
      auth["intent_sig"] = intent.at("intent_sig");
      if (!send(auth)) {
        state = "rejected";
        code = "unavailable";
      }
      return;
    }
    if (op == "challenge" && !Committed() &&
        Exact(j, {"route_id", "nonce", "host_sig"})) {
      auto challenge = Field(j, "nonce");
      if (!Hex(challenge) ||
          !Identity::VerifySignature(
              key, Transcript(intent, "challenge", id, challenge),
              Field(j, "host_sig")))
        return;
      // Persist a new binding only after proof of the host private key.
      if (auto reason = confirm(key); !reason.empty()) {
        state = "rejected";
        code = std::move(reason);
        return;
      }
      auto frame = Frame("commit", intent.at("request_id"), id);
      frame["commit_sig"] =
          identity.Sign(Transcript(intent, "commit", id, challenge));
      route = id;
      nonce = challenge;
      state = "committing";
      if (!send(frame)) state = "unknown";
      return;
    }
    if (!ValidStatus(j)) return;
    const auto next = Field(j, "state"), reason = Field(j, "code");
    if (!Identity::VerifySignature(
            key, Transcript(intent, "result", id, nonce, next, reason),
            Field(j, "result_sig")))
      return;
    if (next == "rejected" ? state == "accepted"
                           : (next == "accepted" ? state != "committing"
                                                 : state != "accepted"))
      return;
    state = next;
    code = reason;
  }
};
}  // namespace crossdesk::power

#endif
