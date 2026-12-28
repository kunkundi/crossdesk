/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-25
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CLIPBOARD_CONTROLLER_H_
#define _CLIPBOARD_CONTROLLER_H_

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "clipboard.h"
#include "clipboard_file_transfer.h"
#include "clipboard_text_channels.h"

namespace crossdesk::gui_detail {
struct RemoteSession;
}

namespace crossdesk {

class GuiRuntime;
class PeerEventHandler;

// Owns clipboard synchronization state and keeps feedback-loop prevention out
// of the main UI coordinator.
class ClipboardController {
public:
  explicit ClipboardController(GuiRuntime &owner);
  ~ClipboardController();

  void SetEventType(uint32_t event_type);
  uint32_t event_type() const;

  void Initialize(bool sync_enabled);
  bool SyncEnabled() const { return sync_generation_.load() != 0; }
  // UI thread. Resume from the current OS clipboard without publishing it.
  void SetSyncEnabled(bool enabled);
  void SetDeviceSyncEnabled(const std::string& device, bool enabled);
  void SetInputCaptured(const std::shared_ptr<gui_detail::RemoteSession>& viewer);
  void Shutdown();
  void ReceiveNativeText(const char* data, size_t size, const std::string& remote,
                         PeerEventHandler& source,
                         const std::shared_ptr<gui_detail::RemoteSession>& viewer);
  void ApplyPendingRemoteText();
  // UI thread only. Write to the OS clipboard without broadcasting to peers.
  bool SetLocalTextWithoutSync(std::string text);
  enum class LocalUpdate { Poll, Check, ExternalChange };
  void HandleLocalUpdate(LocalUpdate update = LocalUpdate::Check);
  // UI thread. Sample a copy that may have arrived just before the paste key.
  struct PasteSample {
    std::shared_ptr<ClipboardWriteReceipt> receipt;
    bool reading = false;
    uint64_t generation = 0;
    uint64_t copy_sequence = 0;
    size_t bytes = 0;
    bool send_failed = false;
    bool image = false;
    bool files = false;
  };
  enum class PasteStep { Sample, CtrlV, AwaitWrite };
  PasteSample PreparePaste(PasteStep step);
  std::shared_ptr<ClipboardWriteReceipt> RequestFilePaste();
  bool FilePasteCurrent(const ClipboardWriteReceipt& receipt, uint64_t sequence);
  void ReportPasteFailure(const char* reason, uint64_t unread_sequence = 0);
  void ReceiveWeb(const char* data, size_t size, const std::string& remote_id,
                   PeerEventHandler* source);
  void ForgetWeb(const std::string& remote_id);
  void RevokeSessionFileOffers(const std::string& remote_id);
  void SetFileSupport(const std::string& remote_id, PeerEventHandler* source, bool supported,
                      bool folders, bool image_ack, bool file_paste);
  void ReceiveFiles(const char* data, size_t size, const std::string& remote_id,
                    PeerEventHandler* source);
  struct Notification {
    uint64_t id = 0;
    ClipboardFileTransfer::ReceiveProgress transfer;
    std::chrono::steady_clock::time_point started, updated;
    Clipboard::FileOfferError offer_error = Clipboard::FileOfferError::NoError;
    bool paste_failed = false;
  };
  std::optional<Notification> NotificationSnapshot();
  void CancelFileReceive(uint64_t id);
  void DismissNotification(uint64_t id);

private:
  struct WebSession;
  struct FileSession;
  bool FileSessionActive(const std::string& remote_id, const std::shared_ptr<FileSession>& session);
  void SendLocalFiles(bool changed, uint64_t copy_sequence = 0);
  void ApplyPendingFiles();
  void UpdateFilePaste();
  void ShowFilePasteFailure();
  // Called under pending_mutex_ when a manifest arrives and before publishing it.
  bool CanReceiveFileOffer(const gui_detail::RemoteSession& viewer, bool image) const;
  std::shared_ptr<ClipboardFileTransfer::ImageReceipt> ImageReceiptFor(
      const std::shared_ptr<gui_detail::RemoteSession>& viewer);
  void StopFiles();
  void ClearFileOffer();
  void RevokeFileOffers();
  void ApplyPendingWrite();
  uint64_t LocalChangeCount() const;
  using LocalVersion = ClipboardTextChannels::LocalVersion;
  LocalVersion CurrentLocalVersion() const;
  void ApplyRemoteCopyNotices();
  void ProtectUnsentText(const std::string& remote);
  void ResetLocalSamples(bool enabled);
  void RecordLocalText(std::string text, uint64_t sequence);
  bool TryQueueRemoteText(uint64_t generation, LocalVersion local, std::string text,
                          const std::string& remote_id, std::function<void(bool)> complete,
                          std::function<bool()> allowed);
  bool QueueRead(uint64_t generation, std::function<void(std::optional<std::string>)> complete);
  bool WebSessionActive(const std::string& remote_id,
                         const std::shared_ptr<WebSession>& session);
  int SendToController(const std::string& remote_id, const std::string& text);
  using SendResult = ClipboardTextChannels::SendResult;
  SendResult SendNativeText(const std::string& remote, PeerEventHandler* events, const std::string& text,
                            const std::function<int(std::string_view)>& send, uint32_t request = 0);
  SendResult SendToViewer(const gui_detail::RemoteSession& viewer, const std::string& text);
  void ReportTextError(size_t bytes, size_t limit);
  struct PendingSend {
    std::chrono::steady_clock::time_point retry_at{};
    bool failed = false;
  };
  using TextDevices = std::unordered_map<std::string, PendingSend>;
  TextDevices TextViewerDevices(const std::string& source_device = {}) const;
  void SendPendingViewerText();
  bool HasLocalRecipient();

  GuiRuntime &owner_;
  uint32_t event_type_ = 0;
  std::atomic<bool> events_enabled_{false};
#if defined(__linux__) && !defined(__OHOS__)
  // Only used when the video backend has no native clipboard sequence.
  std::atomic<uint64_t> sdl_clipboard_changes_{0};
#endif
  // Zero disables content. A fresh generation on resume rejects callbacks that
  // started before a pause, including a pause followed immediately by resume.
  std::atomic<uint64_t> sync_generation_{0};
  uint64_t next_sync_generation_ = 0;  // UI thread only
  std::mutex pending_mutex_;
  // Network to UI, under pending_mutex_. No clipboard content is retained.
  struct RemoteCopyNotice {
    uint64_t change;
    std::weak_ptr<gui_detail::RemoteSession> viewer;
    uint32_t id;
  };
  std::unordered_map<std::string, RemoteCopyNotice> remote_copy_notices_;
  std::deque<std::function<void(std::optional<std::string>)>> pending_reads_;
  struct PendingWrite {
    LocalVersion local;
    std::string text, remote_id;
    std::weak_ptr<gui_detail::RemoteSession> session;
    uint64_t input_generation;
    std::function<void(bool)> complete;
    std::function<bool()> allowed;
#ifdef _WIN32
    // Start at enqueue time, including time spent waiting for the UI.
    std::chrono::steady_clock::time_point expires_at =
        std::chrono::steady_clock::now() + ClipboardTextChannels::kWriteTimeout;
    std::chrono::steady_clock::time_point retry_at{};
#endif
  };
  std::optional<PendingWrite> pending_write_;
  std::string last_text_;
  size_t oversized_text_bytes_ = 0;
  std::optional<uint64_t> failed_text_revision_;  // Allow a fresh copy of the same text to retry.
  // UI thread. A reconnect may replace the session for the same device.
  TextDevices pending_text_devices_;
  // Skip the local copy superseded by this device or current when sync resumed.
  std::unordered_map<std::string, uint64_t> excluded_text_changes_;
  std::mutex web_sessions_mutex_;
  std::unordered_map<std::string, std::shared_ptr<WebSession>> web_sessions_;
  std::mutex file_sessions_mutex_;
  std::unordered_map<std::string, std::shared_ptr<FileSession>> file_sessions_;
  std::atomic<uint64_t> clipboard_revision_{0};
  std::vector<std::string> last_files_;
  ClipboardImage last_image_;
  // No sample until the first eligible peer establishes a local baseline.
  std::optional<uint64_t> sampled_change_;
  bool read_interrupted_ = false;
#ifdef __OHOS__
  std::optional<uint64_t> denied_change_;
  struct ManualPaste {
    uint64_t revision, change;
    size_t bytes;
  } manual_paste_{};
  bool SendManualPaste(const std::shared_ptr<gui_detail::RemoteSession>& viewer, uint64_t change);
#endif
  struct PausedText {
    std::optional<uint64_t> change;
    bool had_sample = false;
    bool external_copy = false;
    TextDevices devices;
  } paused_text_;
  std::chrono::steady_clock::time_point next_poll_{};
  bool local_files_ = false;
  std::weak_ptr<gui_detail::RemoteSession> deferred_file_session_;
#ifdef _WIN32
  // A read that outlived a paste must not later publish to that device.
  std::unordered_map<std::string, uint64_t> expired_reads_;
#endif
  // UI thread. The system clipboard is shared by all stream windows.
  std::optional<uint64_t> file_sequence_on_capture_;
  uint64_t file_sequence_on_release_ = 0;
  std::weak_ptr<gui_detail::RemoteSession> captured_file_session_;
  // A delayed remote manifest may finish only the most recent capture.
  std::weak_ptr<gui_detail::RemoteSession> released_file_session_;
  uint64_t file_revision_on_release_ = 0;
  std::chrono::steady_clock::time_point file_release_deadline_{};
  struct PendingFiles {
    std::string remote;
    std::weak_ptr<FileSession> session;
    std::shared_ptr<ClipboardFilePromise> offer;
    uint64_t revision;
    uint32_t token;
#ifdef _WIN32
    uint64_t queued_sequence = Clipboard::ChangeCount();
#endif
  };
  std::optional<PendingFiles> pending_files_;
  std::optional<PendingFiles> file_offer_;
#if defined(_WIN32) || defined(__APPLE__)
  std::shared_ptr<ClipboardWriteReceipt> file_paste_;
  Clipboard::FilePasteTarget paste_target_;
  std::chrono::steady_clock::time_point publish_deadline_{};
  // Some applications open an attachment only after the user clicks Send.
  struct CachedPaste {
    std::chrono::steady_clock::time_point expires;
    std::shared_ptr<ClipboardFilePromise::Files> files;
  };
  std::deque<CachedPaste> cached_pastes_;
#endif
  std::mutex file_progress_mutex_;
  std::atomic<uint64_t> next_file_progress_id_{0};
  uint64_t dismissed_file_progress_id_ = 0;
  std::optional<Notification> file_progress_;
  std::weak_ptr<FileSession> file_progress_session_;
};

} // namespace crossdesk

#endif // _CLIPBOARD_CONTROLLER_H_
