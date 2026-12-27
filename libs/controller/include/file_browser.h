/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _FILE_BROWSER_H_
#define _FILE_BROWSER_H_

#include <nlohmann/json.hpp>
#include <remote_action.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <set>
#include <vector>

namespace crossdesk {

// Filesystem work is serialized off the UI and RTC threads. The adapter owns
// connection authorization and the existing reliable file transfer engine.
class FileBrowser {
 public:
  using Json = nlohmann::json;
  using Send = std::function<bool(const std::string&, const Json&)>;
  using Enqueue = std::function<bool(const std::string&, const std::string&, uint32_t)>;
  using EnqueueTracked = std::function<bool(const std::string&, const std::string&, uint32_t,
                                            const std::string& transfer_id, bool requested_by_peer)>;
  using Observe = std::function<void(const std::string&, const Json&)>;
  using Reserve = std::function<bool(const std::string&, uint32_t, const std::filesystem::path&)>;
  using Cancel = std::function<bool(const std::string&, uint32_t)>;
  using DropDirectory = std::function<std::filesystem::path(int, int)>;
  using DropTarget = std::shared_future<std::filesystem::path>;
  using DragSources = std::function<std::vector<std::filesystem::path>(int, int)>;
  using Selected = std::function<void(std::vector<std::string>)>;
  using NamedReserve = std::function<bool(const std::string&, uint32_t, const std::filesystem::path&, const std::string&)>;
  using DropError = std::function<void()>;
  struct Event { uint32_t id; Json result; };
  FileBrowser(Send send, Enqueue enqueue, Reserve reserve, Cancel cancel = {},
              DropDirectory drop_directory = {});
  FileBrowser(Send send, EnqueueTracked enqueue, Reserve reserve, Cancel cancel,
              DropDirectory drop_directory, Observe observe, DragSources drag_sources = {}, NamedReserve reserve_named = {});
  ~FileBrowser();
  uint32_t List(const std::string& peer, const std::string& path, bool local);
  void CancelList(const std::string& peer, uint32_t id);
  bool Copy(const std::string& peer, const std::vector<std::string>& paths,
            const std::string& destination, bool download, const std::string& transfer_id = {});
  // Resolve the screen point once for the whole selection, before queuing any bytes.
  bool CopyToPoint(const std::string& peer, std::vector<std::string> paths,
                   int x, int y, DropError error, const std::string& transfer_id = {});
  bool ReadDragSources(const std::string& peer, int x, int y, Selected selected);
  DropTarget CaptureDropTarget(const std::string& peer, int x, int y);
  bool DownloadDrop(const std::string& peer, std::vector<std::string> paths, DropTarget target,
                    const std::string& transfer_id, DropError error);
  void CancelTransfer(const std::string& peer, uint32_t id);
  void CancelBatch(const std::string& peer, const std::string& transfer_id,
                   const std::vector<uint32_t>& file_ids = {});
  void Handle(const std::string& peer, Json message, HostPlatform sender = HostPlatform::Unknown, bool drag_only = false);
  void Disconnect(const std::string& peer);
  uint64_t Generation(const std::string& peer);
  std::vector<Event> TakeEvents(const std::string& peer);
  void Stop();
  static Json Directory(const std::string& path, const std::function<bool()>& cancelled = {});

 private:
  using Clock = std::chrono::steady_clock;
  struct Pending {
    std::string peer;
    uint64_t generation;
    Clock::time_point deadline;
    std::function<void(const Json&)> complete;
  };
  struct Listing {
    uint32_t id;
    uint64_t generation;
    std::string peer, path, cursor;
    Json result;
    std::atomic<bool> cancelled{false};
  };
  struct DirectorySnapshot {
    Json listing;
    uint64_t generation;
    Clock::time_point expires;
  };
  struct UploadItem { uint32_t id; std::string path, directory; uint64_t size = 0; };
  struct UploadJob {
    std::vector<UploadItem> files;
    size_t next = 0, file_count = 0;
    uint64_t total_bytes = 0;
    std::string destination;
    bool notify_peer = false, file_results = false;
    bool cancelled = false;
    std::string transfer_id;
    DropError drop_error;
  };
  bool Post(const std::string& peer, std::function<void()> work);
  void Run();
  void Request(const std::string& peer, Json message,
               std::function<void(const Json&)> complete);
  void Publish(const std::string& peer, uint32_t id, Json result);
  void Serve(const std::string& peer, const Json& message, HostPlatform sender, bool drag_only);
  void Download(const std::string& peer, const std::vector<std::string>& paths,
                const std::string& destination, const std::string& transfer_id);
  void ListPage(const std::shared_ptr<Listing>& listing);
  void FinishList(const std::shared_ptr<Listing>& listing, Json result);
  void ReleaseList(const std::string& peer, const std::string& cursor);
  Json DirectoryPage(const std::string& peer, const Json& message);
  void Upload(const std::string& peer, const std::vector<std::string>& paths,
              const std::string& destination, bool notify_peer = false,
              const std::string& transfer_id = {}, DropError drop_error = {}, bool file_results = false);
  void UploadNext(const std::string& peer, const std::shared_ptr<UploadJob>& job);
  bool BatchCancelled(const std::string& peer, const std::string& transfer_id);
  bool CancelUploadJob(const std::string& peer, const std::string& transfer_id);
  void ClearBatchCancellation(const std::string& peer, const std::string& transfer_id);
  bool Current(const std::string& peer, uint64_t generation);
  void Report(const std::string& peer, Json result, bool notify_peer,
              const std::string& transfer_id = {});
  bool SendMessage(const std::string& peer, Json message);
  Send send_;
  EnqueueTracked enqueue_;
  Reserve reserve_;
  Cancel cancel_;
  DropDirectory drop_directory_;
  Observe observe_;
  DragSources drag_sources_;
  NamedReserve reserve_named_;
  struct DropDownload {
    uint64_t generation;
    std::filesystem::path destination;
    std::set<std::string> roots;
    size_t remaining = 4096;
    Clock::time_point expires;
  };
  // Only the worker can create or redeem a local drop destination.
  std::map<std::pair<std::string, std::string>, DropDownload> drop_downloads_;
  std::mutex mutex_;
  std::condition_variable wake_;
  bool stopping_ = false;
  std::deque<std::function<void()>> jobs_;
  std::map<std::string, uint64_t> generations_;
  std::map<std::string, std::vector<Event>> events_;
  std::map<uint32_t, std::shared_ptr<Listing>> listings_;
  std::set<std::pair<std::string, std::string>> cancelled_batches_;
  // Worker-thread state only.
  std::map<uint32_t, Pending> pending_;
  std::map<std::pair<std::string, std::string>, std::weak_ptr<UploadJob>> upload_jobs_;
  std::map<std::pair<std::string, std::string>, DirectorySnapshot> directory_snapshots_;
  uint64_t next_snapshot_ = 1;
  std::string active_peer_;
  uint64_t active_generation_ = 0;
  std::atomic<uint32_t> next_id_{1};
  std::thread worker_;
};

}  // namespace crossdesk

#endif
