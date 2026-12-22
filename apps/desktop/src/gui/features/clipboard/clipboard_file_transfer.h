/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-16
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CLIPBOARD_FILE_TRANSFER_H_
#define _CLIPBOARD_FILE_TRANSFER_H_

#include <file_transfer_core.h>
#include "clipboard_file_promise.h"
#include "clipboard_image.h"
#include "clipboard_write_receipt.h"
#include <condition_variable>
#include <deque>
#include <memory>
#include <thread>
#include <vector>

namespace crossdesk {

// One negotiated desktop connection. Disk IO and transfer pumping never run
// on the SDL or transport callback threads. Paths are never accepted from peers.
class ClipboardFileTransfer {
 public:
  using Files = ClipboardFilePromise::Files;
  using Send = std::function<int(const std::string&)>;
  using Begin = std::function<std::optional<uint64_t>(bool image)>;
  using Offer = std::function<void(std::shared_ptr<ClipboardFilePromise>, uint64_t, uint32_t)>;
  using Progress = std::function<void(uint32_t, const std::string&, uint64_t, uint64_t,
                                     file_transfer::Status)>;
  struct ReceiveProgress {
    uint32_t token = 0;
    size_t files = 0, completed_files = 0;
    uint64_t total = 0, received = 0;
    std::string name;
    file_transfer::ReceiveStatus status = file_transfer::ReceiveStatus::Receiving;
    bool image = false;
  };
  using OnReceiveProgress = std::function<void(const ReceiveProgress&)>;
  ClipboardFileTransfer(Send send, Begin begin, Offer offer, Progress progress = {},
                        OnReceiveProgress receive_progress = {}, bool folders = false);
  ~ClipboardFileTransfer();
  struct ImageReceipt : ClipboardWriteReceipt {
    using ClipboardWriteReceipt::ClipboardWriteReceipt;
    std::atomic<bool> paste_requested{false};
  };
  std::shared_ptr<ImageReceipt> Copy(std::vector<std::string> paths,
                                     ClipboardImage image = {}, uint64_t revision = 0);
  // A file paste is a separate operation from completing the transfer. One
  // cached batch may be pasted repeatedly, into different foreground windows.
  std::shared_ptr<ClipboardWriteReceipt> PrepareFilePaste(uint64_t revision);
  std::shared_ptr<ClipboardWriteReceipt> IncomingFilePaste(uint32_t token);
  void Published(uint32_t token);
  void Receive(const char* data, size_t size);
  void Paste(uint32_t token);
  void CancelReceive(uint32_t token);
  bool Current(uint32_t token) const {
    return current_receive_token_.load() == token && worker_generation_.load() == generation_.load();
  }
  // Withdraw advertised files and cancel pastes without losing the negotiated channel.
  void Revoke();
  static bool IsRevocation(const std::string& packet);
  static std::string RelayFailure(const char* data, size_t size);
  void Stop();

 private:
  struct Item {
    uint32_t id;
    std::string path, name;
    uint64_t size;
    size_t depth;
    file_transfer::Status status = file_transfer::Status::Idle;
  };
  void Run();
  void RevokeLocked();
  struct LocalCopy {
    std::vector<std::string> paths;
    ClipboardImage image;
    std::shared_ptr<ImageReceipt> receipt;
    uint32_t token = 0;
  };
  void StartCopy(LocalCopy copy);
  void PumpImage(uint32_t published);
  void PumpFilePaste();
  void SendOffer();
  void Handle(const std::string& packet);
  int SendPacket(uint8_t type, uint32_t token, const char* data = nullptr, size_t size = 0);
  void ResetIncoming();
  void ResetOutgoing(file_transfer::Status status = file_transfer::Status::Cancelled);
  void ReportOutgoing();
  void StartNext();
  void StartReceive(uint32_t token);
  void CompleteReceive();
  void FinishApplied();
  void FinishReceive(file_transfer::ReceiveStatus status);
  Send send_;
  Begin begin_;
  Offer offer_;
  Progress progress_;
  OnReceiveProgress receive_progress_;
  const bool folders_;
  std::mutex mutex_, stop_mutex_;
  std::condition_variable wake_;
  bool stopping_ = false;
  // Revocation invalidates the worker's current batch immediately, including
  // when a file on a slow volume is still being read. Only the worker resets IO.
  std::atomic<uint64_t> generation_{0}, worker_generation_{0};
  size_t queued_bytes_ = 0;
  std::deque<std::string> packets_;
  std::deque<uint32_t> cancellations_;
  std::optional<LocalCopy> copy_;
  struct FilePaste : ClipboardWriteReceipt {
    FilePaste(uint32_t batch, uint32_t request, uint64_t revision)
        : ClipboardWriteReceipt(request, revision), token(batch) {}
    const uint32_t token;
    const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
  };
  uint64_t file_revision_ = 0;
  uint32_t file_token_ = 0;
  std::shared_ptr<FilePaste> requested_paste_, incoming_paste_;
  uint32_t published_ = 0;
  uint32_t paste_ = 0;
  std::thread worker_;
  std::atomic<uint32_t> current_receive_token_{0};
  // Worker thread only below.
  uint32_t sent_paste_ = 0;
  std::unique_ptr<file_transfer::Session> outgoing_, incoming_;
  std::shared_ptr<Files> image_cache_;
  std::shared_ptr<ImageReceipt> image_receipt_;
  bool acknowledge_image_ = false, image_published_ = false;
  bool pending_published_ = false, prefetch_ = false;
  std::vector<Item> items_;
  size_t next_ = 0;
  uint32_t send_token_ = 0, receive_token_ = 0, offered_send_token_ = 0;
  uint32_t latest_receive_token_ = 0, offered_token_ = 0;
  std::string pending_offer_;
  uint8_t offer_type_ = 0;
  bool pending_ready_ = false;
  bool ready_ = false;
  bool applied_ = false;
  std::map<uint32_t, uint64_t> expected_;
  std::map<uint32_t, std::string> received_;
  std::map<uint32_t, uint64_t> received_bytes_;
  std::optional<ReceiveProgress> receiving_;
  uint32_t completed_id_ = 0;
  std::shared_ptr<Files> files_;
  std::shared_ptr<ClipboardFilePromise> offered_;
  std::chrono::steady_clock::time_point send_activity_, receive_activity_;
};

}  // namespace crossdesk

#endif
