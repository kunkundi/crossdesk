/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CLIPBOARD_TEXT_CHANNELS_H_
#define _CLIPBOARD_TEXT_CHANNELS_H_

#include <memory>
#include <mutex>
#include <unordered_map>

#include "stream_names.h"
#include "web_clipboard_protocol.h"

namespace crossdesk {

// Both formats share the ordered native clipboard stream. A text frame has
// an embedded NUL in its kind field, which cannot occur in legacy UTF-8 text.
class ClipboardTextChannels {
 public:
  static constexpr size_t kMaxTextBytes = 4 * 1024 * 1024;

  void SetSupport(const std::string& remote, bool supported) {
    std::lock_guard lock(mutex_);
    PeerFor(remote)->supports_chunks = supported;
  }

  void Forget(const std::string& remote) {
    std::lock_guard lock(mutex_);
    peers_.erase(remote);
  }

  enum class SendResult { Sent, PeerLimit, TooLarge, Failed };

  template <typename SendPacket>
  SendResult Send(const std::string& remote, std::string_view text, SendPacket send) {
    if (text.size() > kMaxTextBytes) return SendResult::TooLarge;
    if (text.size() <= kMaxClipboardBytes)
      return send(text) ? SendResult::Sent : SendResult::Failed;

    std::weak_ptr<Peer> connection;
    {
      std::lock_guard lock(mutex_);
      const auto it = peers_.find(remote);
      if (it == peers_.end() || !it->second->supports_chunks) return SendResult::PeerLimit;
      connection = it->second;
    }
    const bool sent = web_clipboard::SendText(text, 0, web_clipboard::kChunkBytes,
        [&](const std::string& frame) { return !connection.expired() && send(frame); },
        kMaxTextBytes);
    return sent ? SendResult::Sent : SendResult::Failed;
  }

  struct Value {
    std::string text;
    std::weak_ptr<void> connection;
  };

  // Called only after admission. HostInfo and clipboard use different
  // streams, so the first chunk can arrive before the sender's HostInfo.
  Value Receive(const std::string& remote, std::string_view data,
                uint64_t generation, uint64_t input_generation) {
    std::lock_guard lock(mutex_);
    if (data.empty() || data.size() > kMaxClipboardBytes) {
      const auto it = peers_.find(remote);
      if (it != peers_.end()) it->second->assembler.Cancel();
      return {};
    }
    const auto& peer = PeerFor(remote);
    if (peer->generation != generation || peer->input_generation != input_generation) {
      peer->assembler.Cancel();
      peer->generation = generation;
      peer->input_generation = input_generation;
    }
    if (data.size() >= web_clipboard::kHeaderBytes &&
        web_clipboard::Read32(data.data()) == web_clipboard::kText)
      return {peer->assembler.ReceiveText(data, kMaxTextBytes), peer};
    peer->assembler.Cancel();
    if (data.find('\0') != std::string_view::npos) return {};
    return {std::string(data), peer};
  }

 private:
  struct Peer {
    bool supports_chunks = false;
    uint64_t generation = 0, input_generation = 0;
    web_clipboard::Assembler assembler;
  };
  const std::shared_ptr<Peer>& PeerFor(const std::string& remote) {
    auto& peer = peers_[remote];
    if (!peer) peer = std::make_shared<Peer>();
    return peer;
  }
  std::mutex mutex_;
  std::unordered_map<std::string, std::shared_ptr<Peer>> peers_;
};

}  // namespace crossdesk

#endif
