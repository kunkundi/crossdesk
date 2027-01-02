#ifndef CROSSDESK_GUI_FILE_TRANSFER_MANAGER_H_
#define CROSSDESK_GUI_FILE_TRANSFER_MANAGER_H_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "file_transfer.h"
#include "transfer_resume.h"
#include <file_browser.h>
#include "runtime/remote_session.h"

namespace crossdesk {

class GuiRuntime;
class PeerEventHandler;

class FileTransferManager {
 public:
  using FileTransferState = gui_detail::FileTransferState;
  using RemoteSession = gui_detail::RemoteSession;
  explicit FileTransferManager(GuiRuntime& owner);
  ~FileTransferManager();
  FileTransferState& global_state();
  FileTransferState& received_state();
  FileTransferState& state_for(const std::shared_ptr<RemoteSession>& props);
  // A reserved ID keeps a DeskHub notification stable while waiting for a slot.
  bool ProcessSelectedFile(const std::string& path, const std::shared_ptr<RemoteSession>& props,
                           const std::string& file_label, const std::string& remote_id = "",
                           uint32_t file_id = 0, const std::string& transfer_id = {},
                           bool requested_by_peer = false);
  void HandleAck(const char* data, size_t size, PeerEventHandler* handler, const std::string& remote);
  void Receive(const char* data, size_t size, PeerEventHandler* handler, const std::string& remote);
  void Connected(PeerEventHandler* handler, const std::string& remote);
  void Cancel(PeerEventHandler* handler, const std::string& remote = "");
  void Interrupt(PeerEventHandler* handler, const std::string& remote);
  void AdvertiseResume(HostInfo& info) const;
  bool ResumeTransfer(const std::string& remote, uint32_t file_id, bool restart = false);
  void DiscardTransfer(const std::string& remote, uint32_t file_id);
  bool CancelSend(uint32_t file_id);
  void ArchiveSession(const std::shared_ptr<RemoteSession>& session);
  void Poll();
  void Shutdown();
  FileBrowser& browser() { return browser_; }
  uint32_t ListBrowserDirectory(const std::string& remote, const std::string& path, bool local);
  bool OpenBrowser(const std::string& remote);
  void SetBrowserSupport(PeerEventHandler* handler, const std::string& remote, bool supported,
                         HostPlatform platform, bool drag_sources, const std::string& run = {});
  bool SupportsDragSources(const std::string& remote);
  enum class BrowserStatus { Unavailable, Available, Requested, Open };
  BrowserStatus BrowserStatusFor(const std::string& remote);
  bool BrowserSupported(const std::string& remote) {
    return BrowserStatusFor(remote) != BrowserStatus::Unavailable;
  }
  bool TakeBrowserReady(const std::string& remote, uint64_t generation);
  bool BrowserConnected(const std::string& remote);
  bool HandleBrowser(const char* data, size_t size, PeerEventHandler* handler,
                     const std::string& remote);
  std::vector<FileTransferState::FileTransferInfo> BrowserTransfers(const std::string& remote);
  bool Copy(const std::string& remote, const std::vector<std::string>& paths,
            const std::string& destination, bool download);
  bool DownloadDrop(const std::string& remote, std::vector<std::string> paths,
                    FileBrowser::DropTarget target, FileBrowser::DropError error);
  bool CopyToPoint(const std::string& remote, std::vector<std::string> paths,
                   int x, int y, FileBrowser::DropError error);
  std::vector<FileTransferState::FileTransferInfo> TransferTasks(const std::string& remote = {});
  void CancelBrowserTransfer(const std::string& remote, uint32_t file_id);

 private:
  using Entry = file_transfer::ResumeCache::Entry;
  using Json = FileBrowser::Json;
  using QueuedFile = FileTransferState::QueuedFile;
  void CloseTransfers(PeerEventHandler* handler, const std::string& remote, bool interrupted);
  std::string ResumePeer(const std::string& remote, PeerEventHandler* expected = nullptr);
  void ConfigureVerification(const std::shared_ptr<FileReceiver>& receiver,
                             const std::string& remote, const std::string& peer);
  bool PostVerification(std::function<void()> task);
  bool EnqueueResume(const std::string& remote, const Entry& item, bool restart);
  void HandleResume(const std::string& remote, const std::shared_ptr<PeerEventHandler>& events,
                    const Json& message, bool opened);
  void AcceptResume(const std::string& remote, const std::shared_ptr<PeerEventHandler>& events,
                    const Json& message, Entry item);
  bool PrepareVerifiedSend(const QueuedFile& file, PeerEventHandler* events,
                           const std::function<bool()>& stopped, Entry& item);
  void AnnotateSuspended(const std::string& remote, std::vector<FileTransferState::FileTransferInfo>& files);
  bool ReserveFile(const std::string& remote, uint32_t id, const std::filesystem::path& directory,
                   const std::string& name);
  void DisconnectBrowser(const std::string& remote);
  void FinishRemoteFile(PeerEventHandler* handler, const std::string& remote, const FileBrowser::Json& message);
  std::string BeginBatch(const std::string& remote, const std::vector<std::string>& paths, bool download);
  void ObserveTransfer(const std::string& remote, const FileBrowser::Json& message);
  struct Sender {
    std::shared_ptr<file_transfer::Session> session;
    std::shared_ptr<PeerEventHandler> handler;
    std::string remote;
  };
  struct Receiver {
    std::shared_ptr<FileReceiver> session;
    std::shared_ptr<PeerEventHandler> handler;
    std::filesystem::path default_directory;
  };
  void ProcessQueue(std::shared_ptr<RemoteSession> props);
  std::shared_ptr<FileReceiver> ReceiverFor(PeerEventHandler* handler, const std::string& remote,
                                            std::filesystem::path* directory = nullptr);
  bool SendBrowser(const std::string& remote, const FileBrowser::Json& message,
                   PeerEventHandler* expected = nullptr);
  bool SendBrowserFrame(const std::string& remote, const char* data, size_t size,
                        const std::string& label, PeerEventHandler* expected = nullptr);
  void UpdateProgress(FileTransferState& state,
                      const file_transfer::SendState& progress,
                      TransferRates rates);
  void UpdateReceiveProgress(const file_transfer::ReceiveState& progress,
                             std::unordered_map<uint32_t, size_t>& notifications,
                             const std::string& remote_id);
  std::mutex workers_mutex_, sessions_mutex_, wake_mutex_;
  std::condition_variable wake_;
  std::vector<std::future<void>> workers_;
  std::atomic<bool> stopping_{false};
  std::unordered_map<uint32_t, Sender> senders_;
  std::unordered_map<PeerEventHandler*, std::unordered_map<std::string, Receiver>> receivers_;
  std::unordered_map<PeerEventHandler*, std::set<std::string>> disconnected_;
  GuiRuntime& owner_;
  FileTransferState global_state_;
  // Keep received files separate from outgoing queues.
  FileTransferState received_state_;
  // Received files and batches use unique local IDs and share the receive list lock.
  std::unordered_map<uint32_t, TransferRateSampler> rate_samples_;
  // The batch headers and incoming reservations share the receive list lock.
  std::map<std::string, FileTransferState::FileTransferInfo> batches_;
  std::map<uint32_t, FileTransferState::FileTransferInfo> archived_uploads_;
  std::map<std::pair<std::string, uint32_t>, size_t> reserved_rows_;
  std::set<std::pair<std::string, uint32_t>> legacy_downloads_;
  std::mutex browser_mutex_;
  std::map<std::string, std::shared_ptr<PeerEventHandler>> browser_peers_;
  struct BrowserAccess {
    bool opened = false;  // Only a local OpenBrowser can grant directory access.
    bool requested = false;
    bool refresh_pending = false;
  };
  std::map<std::string, BrowserAccess> browser_access_;
  struct BrowserCapabilities {
    bool supported;
    HostPlatform platform;
    bool drag_sources;
    std::string resume_peer;
  };
  std::map<std::string, BrowserCapabilities> browser_capabilities_;
  const std::string run_id_ = file_transfer::RandomToken();
  file_transfer::ResumeCache suspended_;
  struct PendingReply {
    std::string peer, token, phase;
    Json reply;
  };
  std::mutex replies_mutex_;
  std::condition_variable reply_ready_;
  std::map<uint32_t, PendingReply> replies_;
  std::atomic<unsigned> checking_{0};
  FileBrowser browser_;

  struct IncomingChunk {
    std::shared_ptr<FileReceiver> receiver;
    std::filesystem::path directory;
    std::vector<char> bytes;
  };
  void WriteIncoming();
  void PollReceivers();
  std::mutex incoming_mutex_;
  std::condition_variable incoming_ready_;
  std::deque<IncomingChunk> incoming_;
  size_t incoming_bytes_ = 0;
  std::thread writer_;
};

}  // namespace crossdesk

#endif
