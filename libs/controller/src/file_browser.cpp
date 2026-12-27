#include "file_browser.h"

#include <file_transfer_core.h>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string_view>

namespace crossdesk {
namespace {
using Json = FileBrowser::Json;
namespace fs = std::filesystem;
constexpr size_t kPageEntries = 512;
constexpr size_t kPageBytes = 45000;
fs::path PathFromUtf8(std::string_view value) {
  return fs::path(std::u8string(value.begin(), value.end()));
}
std::string Utf8(const fs::path& path) {
  const auto value = path.u8string();
  return {value.begin(), value.end()};
}
bool HasWindowsDrive(std::string_view path) {
  return path.size() >= 2 && std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':';
}
std::string WireDirectory(const fs::path& relative, bool windows_destination) {
  // Only manifest directories cross filesystem boundaries. Source paths and
  // the absolute destination are interpreted by their owning platform.
  const auto value = relative.generic_u8string();
  // A literal POSIX backslash cannot be represented in a Windows folder name.
  // Catch it during the scan, before even an older receiver creates folders.
  if (windows_destination && value.find(u8'\\') != std::u8string::npos)
    throw std::runtime_error("incompatible_directory_name");
  return {value.begin(), value.end()};
}
fs::path Home() {
#ifdef _WIN32
  const auto* home = _wgetenv(L"USERPROFILE");
  return home ? fs::path(home) : fs::current_path();
#else
  const auto* home = std::getenv("HOME");
  return home ? PathFromUtf8(home) : fs::current_path();
#endif
}
Json Failure(const std::string& reason) { return {{"ok", false}, {"error", reason}}; }
template <typename FileTime>
auto SystemTime(FileTime time, FileTime file_now, std::chrono::system_clock::time_point system_now) {
  using Clock = typename FileTime::clock;
  if constexpr (requires { Clock::to_sys(time); })
    return std::chrono::time_point_cast<std::chrono::system_clock::duration>(Clock::to_sys(time));
  else
    return std::chrono::time_point_cast<std::chrono::system_clock::duration>(time - file_now + system_now);
}
std::pair<std::string, size_t> ParseCursor(const std::string& cursor) {
  const auto split = cursor.find(':');
  if (cursor.size() > 64 || split == std::string::npos || !split)
    throw std::runtime_error("invalid_listing");
  size_t offset = 0;
  const auto end = cursor.data() + cursor.size();
  const auto parsed = std::from_chars(cursor.data() + split + 1, end, offset);
  if (parsed.ec != std::errc{} || parsed.ptr != end)
    throw std::runtime_error("invalid_listing");
  return {cursor.substr(0, split), offset};
}
Json Page(const Json& listing, size_t offset, const std::string& snapshot) {
  const auto& entries = listing.at("entries");
  if (offset > entries.size()) throw std::runtime_error("invalid_listing");
  Json page{{"ok", true}, {"path", listing.at("path")}, {"parent", listing.at("parent")},
      {"entries", Json::array()}, {"offset", offset}, {"total", entries.size()}};
  size_t next = offset, bytes = 0;
  while (next < entries.size() && next - offset < kPageEntries) {
    const auto entry_bytes = entries[next].dump(-1, ' ', false, Json::error_handler_t::replace).size() + 1;
    if (entry_bytes > kPageBytes) throw std::runtime_error("invalid_listing");
    if (bytes + entry_bytes > kPageBytes) break;
    page["entries"].push_back(entries[next++]);
    bytes += entry_bytes;
  }
  page["truncated"] = next < entries.size();
  page["next"] = next < entries.size() && !snapshot.empty()
      ? snapshot + ":" + std::to_string(next) : "";
  return page;
}
std::string Text(const Json& value, const char* key) {
  const auto& field = value.at(key);
  if (!field.is_string()) throw std::runtime_error("invalid_request");
  auto text = field.get<std::string>();
  if (text.size() > 4096 || text.find('\0') != std::string::npos)
    throw std::runtime_error("invalid_path");
  return text;
}
fs::path ExistingDirectory(const std::string& path) {
  if (path.empty()) throw std::runtime_error("invalid_path");
  auto input = PathFromUtf8(path);
  if (!input.is_absolute()) throw std::runtime_error("invalid_path");
  std::error_code ec;
  auto result = fs::canonical(input, ec);
  if (ec || !fs::is_directory(result, ec)) throw std::runtime_error("directory_unavailable");
  return result;
}
fs::path Destination(const fs::path& root, std::string relative, char separator) {
  if (separator == '\\') {
    if (HasWindowsDrive(relative)) throw std::runtime_error("invalid_path");
    std::replace(relative.begin(), relative.end(), '\\', '/');
  } else if (relative.find('\\') != std::string::npos &&
             (!separator || fs::path::preferred_separator == '\\')) {
    // Its meaning is ambiguous for an unidentified legacy sender. A literal
    // backslash from a POSIX sender is only representable on POSIX receivers.
    throw std::runtime_error(separator ? "incompatible_directory_name" : "unknown_directory_separator");
  }
  auto path = PathFromUtf8(relative);
  if (path.has_root_path()) throw std::runtime_error("invalid_path");
  auto result = root;
  for (const auto& component : path) {
    if (component.has_root_path() || component == "." || component == "..")
      throw std::runtime_error("invalid_path");
    result /= component;
    std::error_code ec;
    // Do not follow links within a transferred folder hierarchy.
    if (fs::is_symlink(fs::symlink_status(result, ec))) throw std::runtime_error("symbolic_link");
    ec.clear();
    fs::create_directory(result, ec);
    if (ec && ec != std::errc::file_exists) throw std::runtime_error("directory_not_writable");
    if (!fs::is_directory(result)) throw std::runtime_error("directory_not_writable");
  }
  return result;
}
}

FileBrowser::FileBrowser(Send send, Enqueue enqueue, Reserve reserve, Cancel cancel,
                         DropDirectory drop_directory)
    : FileBrowser(std::move(send),
          [enqueue = std::move(enqueue)](const auto& peer, const auto& path, uint32_t id,
                                         const std::string&, bool) { return enqueue(peer, path, id); },
          std::move(reserve), std::move(cancel), std::move(drop_directory), {}) {}

FileBrowser::FileBrowser(Send send, EnqueueTracked enqueue, Reserve reserve, Cancel cancel,
                         DropDirectory drop_directory, Observe observe, DragSources drag_sources, NamedReserve reserve_named)
    : send_(std::move(send)), enqueue_(std::move(enqueue)), reserve_(std::move(reserve)), cancel_(std::move(cancel)),
      drop_directory_(std::move(drop_directory)), observe_(std::move(observe)),
      drag_sources_(std::move(drag_sources)), reserve_named_(std::move(reserve_named)), worker_([this] { Run(); }) {}
FileBrowser::~FileBrowser() { Stop(); }
void FileBrowser::Stop() {
  { std::lock_guard lock(mutex_); stopping_ = true; jobs_.clear();
    for (const auto& [_, listing] : listings_) listing->cancelled = true;
    listings_.clear();
  }
  wake_.notify_all();
  if (worker_.joinable()) worker_.join();
}
bool FileBrowser::Post(const std::string& peer, std::function<void()> work) {
  std::lock_guard lock(mutex_);
  if (stopping_ || jobs_.size() >= 512) return false;
  const auto generation = generations_[peer];
  jobs_.push_back([this, peer, generation, work = std::move(work)] {
    { std::lock_guard lock(mutex_);
      if (stopping_ || generations_[peer] != generation) return;
    }
    active_peer_ = peer; active_generation_ = generation;
    work();
  });
  wake_.notify_one();
  return true;
}
void FileBrowser::Run() {
  for (;;) {
    std::function<void()> work;
    {
      std::unique_lock lock(mutex_);
      wake_.wait_for(lock, std::chrono::milliseconds(250), [this] { return stopping_ || !jobs_.empty(); });
      if (stopping_) return;
      if (!jobs_.empty()) { work = std::move(jobs_.front()); jobs_.pop_front(); }
    }
    try { if (work) work(); } catch (...) { /* Invalid peer data cannot kill the worker. */ }
    std::erase_if(drop_downloads_, [](const auto& entry) { return Clock::now() >= entry.second.expires; });
    std::erase_if(directory_snapshots_, [](const auto& entry) {
      return Clock::now() >= entry.second.expires;
    });
    for (auto it = pending_.begin(); it != pending_.end();) {
      if (Clock::now() < it->second.deadline) { ++it; continue; }
      auto pending = std::move(it->second); it = pending_.erase(it);
      if (Current(pending.peer, pending.generation)) {
        active_peer_ = pending.peer; active_generation_ = pending.generation;
        pending.complete(Failure("timeout"));
      }
    }
  }
}
bool FileBrowser::Current(const std::string& peer, uint64_t generation) {
  std::lock_guard lock(mutex_);
  return !stopping_ && generations_[peer] == generation;
}
void FileBrowser::Report(const std::string& peer, Json result, bool notify_peer,
                         const std::string& transfer_id) {
  if (!transfer_id.empty()) result["transfer_id"] = transfer_id;
  if (!Current(peer, active_generation_)) return;
  if (!notify_peer && observe_) observe_(peer, result);
  Publish(peer, 0, result);
  if (notify_peer) {
    result["op"] = "notice"; result["id"] = next_id_++;
    SendMessage(peer, std::move(result));
  }
}
bool FileBrowser::SendMessage(const std::string& peer, Json message) {
  { std::lock_guard lock(mutex_);
    if (stopping_ || (peer == active_peer_ && generations_[peer] != active_generation_)) return false;
  }
  message["type"] = "file_browser"; message["version"] = 1;
  return send_(peer, message);
}
void FileBrowser::Publish(const std::string& peer, uint32_t id, Json result) {
  std::lock_guard lock(mutex_);
  auto& events = events_[peer];
  if (id) {
    for (auto& event : events) {
      if (event.id == id && event.result.value("loading", false)) {
        event.result = std::move(result);
        return;
      }
    }
  }
  if (events.size() < 512) events.push_back({id, std::move(result)});
}
std::vector<FileBrowser::Event> FileBrowser::TakeEvents(const std::string& peer) {
  std::lock_guard lock(mutex_);
  std::vector<Event> result; result.swap(events_[peer]); return result;
}
uint64_t FileBrowser::Generation(const std::string& peer) {
  std::lock_guard lock(mutex_);
  const auto found = generations_.find(peer);
  return found == generations_.end() ? 0 : found->second;
}
void FileBrowser::Disconnect(const std::string& peer) {
  {
    std::lock_guard lock(mutex_);
    ++generations_[peer]; events_.erase(peer);
    std::erase_if(cancelled_batches_, [&](const auto& entry) { return entry.first == peer; });
    std::erase_if(listings_, [&](auto& entry) {
      if (entry.second->peer != peer) return false;
      entry.second->cancelled = true;
      return true;
    });
  }
  Post(peer, [this, peer] {
    std::erase_if(pending_, [&](const auto& entry) { return entry.second.peer == peer; });
    std::erase_if(upload_jobs_, [&](const auto& entry) { return entry.first.first == peer; });
    std::erase_if(drop_downloads_, [&](const auto& entry) { return entry.first.first == peer; });
    std::erase_if(directory_snapshots_, [&](const auto& entry) { return entry.first.first == peer; });
    Publish(peer, 0, Failure("disconnected"));
  });
}
void FileBrowser::Request(const std::string& peer, Json message,
                          std::function<void(const Json&)> complete) {
  if (pending_.size() >= 256) { complete(Failure("busy")); return; }
  const auto id = next_id_++;
  message["id"] = id;
  pending_.emplace(id, Pending{peer, active_generation_, Clock::now() + std::chrono::seconds(12), std::move(complete)});
  if (!SendMessage(peer, std::move(message))) {
    auto done = std::move(pending_.at(id).complete); pending_.erase(id);
    done(Failure("disconnected"));
  }
}
uint32_t FileBrowser::List(const std::string& peer, const std::string& path, bool local) {
  const auto id = next_id_++;
  auto listing = std::make_shared<Listing>();
  listing->id = id; listing->peer = peer; listing->path = path;
  {
    std::lock_guard lock(mutex_);
    listing->generation = generations_[peer];
    listings_[id] = listing;
  }
  Post(peer, [this, listing, local] {
    if (listing->cancelled) return;
    if (local) FinishList(listing, Directory(listing->path, [listing] { return listing->cancelled.load(); }));
    else ListPage(listing);
  });
  return id;
}
void FileBrowser::CancelList(const std::string& peer, uint32_t id) {
  std::lock_guard lock(mutex_);
  const auto found = listings_.find(id);
  if (found != listings_.end() && found->second->peer == peer) {
    found->second->cancelled = true;
    listings_.erase(found);
  }
  if (const auto events = events_.find(peer); events != events_.end())
    std::erase_if(events->second, [id](const auto& event) { return event.id == id; });
}
void FileBrowser::FinishList(const std::shared_ptr<Listing>& listing, Json result) {
  std::lock_guard lock(mutex_);
  if (listing->cancelled || stopping_ || generations_[listing->peer] != listing->generation) return;
  listings_.erase(listing->id);
  auto& events = events_[listing->peer];
  std::erase_if(events, [&](const auto& event) { return event.id == listing->id; });
  if (events.size() < 512) events.push_back({listing->id, std::move(result)});
}
void FileBrowser::ReleaseList(const std::string& peer, const std::string& cursor) {
  if (!cursor.empty()) Request(peer, {{"op", "list_cancel"}, {"cursor", cursor}}, [](const Json&) {});
}
void FileBrowser::ListPage(const std::shared_ptr<Listing>& listing) {
  if (listing->cancelled) { ReleaseList(listing->peer, listing->cursor); return; }
  Json request{{"op", "list"}, {"path", listing->path}, {"pagination", 1}};
  if (!listing->cursor.empty()) request["cursor"] = listing->cursor;
  Request(listing->peer, std::move(request), [this, listing](const Json& page) {
    std::string next;
    try {
      next = page.value("next", std::string{});
      if (listing->cancelled) { ReleaseList(listing->peer, next.empty() ? listing->cursor : next); return; }
      if (!page.value("ok", false)) {
        ReleaseList(listing->peer, listing->cursor);
        FinishList(listing, page); return;
      }
      const auto& entries = page.at("entries");
      if (!entries.is_array() || entries.size() > 2000 || next.size() > 64)
        throw std::runtime_error("invalid_listing");
      if ((page.contains("offset") && !page["offset"].is_number_unsigned()) ||
          (page.contains("total") && !page["total"].is_number_unsigned()) ||
          (!next.empty() && !page.value("truncated", false)))
        throw std::runtime_error("invalid_listing");
      if (page.value("truncated", false) && next.empty())
        throw std::runtime_error("pagination_unsupported");
      const bool first = listing->result.is_null();
      const size_t offset = first ? 0 : listing->result.at("entries").size();
      if (page.value("offset", offset) != offset ||
          (!first && (page.at("path") != listing->result.at("path") ||
                      page.at("parent") != listing->result.at("parent") ||
                      page.at("total") != listing->result.at("total"))))
        throw std::runtime_error("invalid_listing");
      const size_t total = page.value("total", entries.size());
      if (total < offset || entries.size() > total - offset ||
          (next.empty() ? offset + entries.size() != total : entries.empty() || offset + entries.size() >= total))
        throw std::runtime_error("invalid_listing");
      if (!next.empty() && ParseCursor(next).second != offset + entries.size())
        throw std::runtime_error("invalid_listing");
      if (first) {
        listing->result = {{"ok", true}, {"path", page.at("path")}, {"parent", page.at("parent")},
            {"entries", Json::array()}, {"total", total}, {"truncated", false}};
      }
      auto& all = listing->result["entries"].get_ref<Json::array_t&>();
      all.insert(all.end(), entries.begin(), entries.end());
      if (next.empty()) { FinishList(listing, std::move(listing->result)); return; }
      listing->cursor = next;
      Publish(listing->peer, listing->id, {{"ok", true}, {"loading", true},
          {"loaded", all.size()}, {"total", total}});
      // Yield between pages so newer navigation and transfer work can run.
      Post(listing->peer, [this, listing] { ListPage(listing); });
    } catch (const std::exception& error) {
      ReleaseList(listing->peer, next.empty() ? listing->cursor : next);
      FinishList(listing, Failure(std::string(error.what()) == "pagination_unsupported"
          ? "pagination_unsupported" : "invalid_listing"));
    }
  });
}
bool FileBrowser::Copy(const std::string& peer, const std::vector<std::string>& paths,
                       const std::string& destination, bool download, const std::string& transfer_id) {
  return Post(peer, [this, peer, paths, destination, download, transfer_id] {
    if (!download) {
      Upload(peer, paths, destination, false, transfer_id);
      return;
    }
    Download(peer, paths, destination, transfer_id);
  });
}
void FileBrowser::Download(const std::string& peer, const std::vector<std::string>& paths,
                           const std::string& destination, const std::string& transfer_id) {
  Json request{{"op", "copy"}, {"paths", paths}, {"destination", destination}};
  if (!transfer_id.empty()) {
    request["transfer_id"] = transfer_id;
    request["file_results"] = true;
  }
  Request(peer, std::move(request), [this, peer, transfer_id](const Json& reply) {
    if (!reply.value("ok", false)) {
      drop_downloads_.erase({peer, transfer_id});
      Report(peer, reply, false, transfer_id);
    }
    else {
      if (observe_ && !reply.contains("transfer_id"))
        observe_(peer, {{"op", "legacy"}, {"transfer_id", transfer_id}});
      Publish(peer, 0, reply);
    }
  });
}
bool FileBrowser::CopyToPoint(const std::string& peer, std::vector<std::string> paths,
                              int x, int y, DropError error, const std::string& transfer_id) {
  if (!error) return false;
  return Post(peer, [this, peer, paths = std::move(paths), x, y, error = std::move(error), transfer_id]() mutable {
    Request(peer, {{"op", "drop_directory"}, {"x", x}, {"y", y}},
        [this, peer, paths = std::move(paths), error = std::move(error), transfer_id](const Json& reply) {
          if (!reply.value("ok", false)) {
            Report(peer, reply, false, transfer_id);
            error();
            return;
          }
          try {
            Upload(peer, paths, Text(reply, "destination"), false, transfer_id, error);
          } catch (const std::exception&) { error(); }
        });
  });
}
bool FileBrowser::ReadDragSources(const std::string& peer, int x, int y, Selected selected) {
  return Post(peer, [this, peer, x, y, selected = std::move(selected)] {
    Request(peer, {{"op", "drag_sources"}, {"x", x}, {"y", y}}, [selected](const Json& reply) {
      std::vector<std::string> paths;
      const auto items = reply.find("paths");
      if (reply.value("ok", false) && items != reply.end() && items->is_array() && items->size() <= 256) {
        for (const auto& item : *items) {
          if (!item.is_string()) { paths.clear(); break; }
          paths.push_back(item.get<std::string>());
        }
      }
      selected(std::move(paths));
    });
  });
}

FileBrowser::DropTarget FileBrowser::CaptureDropTarget(const std::string& peer, int x, int y) {
  auto result = std::make_shared<std::promise<fs::path>>();
  auto target = result->get_future().share();
  if (!Post(peer, [this, x, y, result] {
        try { result->set_value(drop_directory_ ? drop_directory_(x, y) : fs::path{}); }
        catch (...) { result->set_exception(std::current_exception()); }
      })) result->set_value({});
  return target;
}

bool FileBrowser::DownloadDrop(const std::string& peer, std::vector<std::string> paths,
                               DropTarget target, const std::string& id, DropError error) {
  return Post(peer, [this, peer, paths = std::move(paths), target = std::move(target), id, error = std::move(error)] {
    try {
      if (!target.valid() || target.wait_for(std::chrono::seconds(0)) != std::future_status::ready ||
          !reserve_named_ || paths.empty() || paths.size() > 256 ||
          id.empty() || drop_downloads_.size() >= 64) throw std::runtime_error("invalid_request");
      // CaptureDropTarget queued the hit test at button-up on this worker,
      // before any subsequent selection reply or download request.
      const auto root = ExistingDirectory(Utf8(target.get()));
      DropDownload drop{active_generation_, root, {}, 4096, Clock::now() + std::chrono::minutes(5)};
      for (const auto& path : paths) {
        const auto slash = path.find_last_of(HasWindowsDrive(path) || path.starts_with("\\\\") ? "/\\" : "/");
        const auto name = path.substr(slash == path.npos ? 0 : slash + 1);
        if (name.empty() || name == "." || name == ".." || name.find('\0') != name.npos ||
            PathFromUtf8(name).filename() != PathFromUtf8(name)) throw std::runtime_error("invalid_path");
        drop.roots.insert(name);
      }
      if (!drop_downloads_.emplace(std::make_pair(peer, id), std::move(drop)).second)
        throw std::runtime_error("invalid_request");
      Download(peer, paths, Utf8(root), id);
    } catch (const std::exception& ex) {
      Report(peer, Failure(ex.what()), false, id);
      if (error) error();
    }
  });
}
void FileBrowser::CancelTransfer(const std::string& peer, uint32_t id) {
  Post(peer, [this, peer, id] {
    Request(peer, {{"op", "cancel"}, {"file_id", id}}, [this, peer](const Json& result) {
      Publish(peer, 0, result);
    });
  });
}
void FileBrowser::CancelBatch(const std::string& peer, const std::string& transfer_id,
                              const std::vector<uint32_t>& file_ids) {
  if (transfer_id.empty() || transfer_id.size() > 4096 || transfer_id.find('\0') != transfer_id.npos) return;
  {
    std::lock_guard lock(mutex_);
    if (stopping_) return;
    cancelled_batches_.emplace(peer, transfer_id);
  }
  wake_.notify_one();
  Post(peer, [this, peer, transfer_id, file_ids] {
    drop_downloads_.erase({peer, transfer_id});
    CancelUploadJob(peer, transfer_id);
    Json message{{"op", "cancel_batch"}, {"transfer_id", transfer_id},
                 {"id", next_id_++}};
    if (!file_ids.empty()) message["file_ids"] = file_ids;
    SendMessage(peer, std::move(message));
  });
}
void FileBrowser::Handle(const std::string& peer, Json message, HostPlatform sender, bool drag_only) {
  const auto operation = message.find("op");
  const auto transfer = message.find("transfer_id");
  if (operation != message.end() && operation->is_string() && operation->get_ref<const std::string&>() == "cancel_batch" &&
      transfer != message.end() && transfer->is_string() &&
      transfer->get_ref<const std::string&>().size() <= 4096 &&
      transfer->get_ref<const std::string&>().find('\0') == std::string::npos &&
      !transfer->get_ref<const std::string&>().empty()) {
    std::lock_guard lock(mutex_);
    if (!stopping_) cancelled_batches_.emplace(peer, transfer->get_ref<const std::string&>());
  }
  Post(peer, [this, peer, message = std::move(message), sender, drag_only] {
    try {
      if (message.at("version") != 1 || !message.at("id").is_number_unsigned()) return;
      const auto wide_id = message.at("id").get<uint64_t>();
      if (!wide_id || wide_id > UINT32_MAX) return;
      const auto id = static_cast<uint32_t>(wide_id);
      if (message.value("op", "") == "notice") {
        const auto key = std::make_pair(peer, message.value("transfer_id", std::string{}));
        auto drop = drop_downloads_.find(key);
        if (drag_only && (drop == drop_downloads_.end() || drop->second.generation != active_generation_)) return;
        if (message.at("ok").is_boolean()) {
          if (drop != drop_downloads_.end() &&
              (!message.at("ok").get<bool>() || message.value("message", "") == "queued"))
            drop_downloads_.erase(drop);
          if (observe_) observe_(peer, message);
          Publish(peer, 0, message);
        }
        return;
      }
      if (message.value("op", "") == "reply") {
        const auto it = pending_.find(id);
        if (it == pending_.end() || it->second.peer != peer || !message.at("ok").is_boolean()) return;
        const auto generation = it->second.generation;
        auto done = std::move(it->second.complete); pending_.erase(it);
        if (!Current(peer, generation)) return;
        active_generation_ = generation;
        done(message);
      } else Serve(peer, message, sender, drag_only);
    } catch (...) { }
  });
}

FileBrowser::Json FileBrowser::Directory(const std::string& value, const std::function<bool()>& cancelled) {
  try {
    Json entries = Json::array();
    if (value == "@roots") {
#ifdef _WIN32
      for (char drive = 'A'; drive <= 'Z'; ++drive) {
        const std::string root = std::string(1, drive) + ":\\";
        std::error_code ec;
        if (fs::is_directory(PathFromUtf8(root), ec))
          entries.push_back({{"name", root}, {"path", root}, {"directory", true}, {"size", 0}, {"modified", ""}, {"link", false}});
      }
#else
      entries.push_back({{"name", "/"}, {"path", "/"}, {"directory", true}, {"size", 0}, {"modified", ""}, {"link", false}});
#endif
      return {{"ok", true}, {"path", value}, {"parent", ""}, {"entries", entries}, {"truncated", false}};
    }
    auto path = ExistingDirectory(value.empty() ? Utf8(Home()) : value);
    std::error_code ec;
    fs::directory_iterator it(path, ec), end;
    if (ec) return Failure("directory_unavailable");
    // Reuse one clock offset for every entry so equal timestamps stay equal.
    const auto file_now = fs::file_time_type::clock::now();
    const auto system_now = std::chrono::system_clock::now();
    for (; it != end; it.increment(ec)) {
      if (cancelled && cancelled()) return Failure("cancelled");
      if (ec) return Failure("directory_unavailable");
      const auto name = Utf8(it->path().filename());
      if (name.rfind(".crossdesk-", 0) == 0) continue;
      std::error_code error;
      const auto status = it->symlink_status(error);
      if (error) continue;
      const bool link = fs::is_symlink(status);
      const bool directory = it->is_directory(error);
      if (!directory && !link && !fs::is_regular_file(status)) continue;
      uint64_t size = 0;
      if (!directory && !link) { size = it->file_size(error); if (error) size = 0; }
      std::string modified;
      Json modified_ms = nullptr;
      const auto time = it->last_write_time(error);
      if (!error) {
        const auto system_time = SystemTime(time, file_now, system_now);
        modified_ms = std::chrono::duration_cast<std::chrono::milliseconds>(system_time.time_since_epoch()).count();
        const auto stamp = std::chrono::system_clock::to_time_t(system_time);
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &stamp);
#else
        localtime_r(&stamp, &tm);
#endif
        char buffer[32]; std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &tm);
        modified = buffer;
      }
      Json entry{{"name", name}, {"directory", directory}, {"size", size}, {"modified", modified},
          {"modified_ms", modified_ms}, {"link", link}};
      entries.push_back(std::move(entry));
    }
    if (ec) return Failure("directory_unavailable");
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
      if (a["directory"] != b["directory"]) return a["directory"] == true;
      auto first = a["name"].template get<std::string>(), second = b["name"].template get<std::string>();
      const auto lower = [](unsigned char c) { return std::tolower(c); };
      auto folded_first = first, folded_second = second;
      std::transform(folded_first.begin(), folded_first.end(), folded_first.begin(), lower);
      std::transform(folded_second.begin(), folded_second.end(), folded_second.begin(), lower);
      return folded_first == folded_second ? first < second : folded_first < folded_second;
    });
    return {{"ok", true}, {"path", Utf8(path)}, {"parent", Utf8(path.parent_path())},
            {"entries", std::move(entries)}, {"truncated", false}};
  } catch (...) { return Failure("directory_unavailable"); }
}

FileBrowser::Json FileBrowser::DirectoryPage(const std::string& peer, const Json& message) {
  const auto now = Clock::now();
  const auto cursor = message.value("cursor", std::string{});
  if (!cursor.empty()) {
    const auto [token, offset] = ParseCursor(cursor);
    const auto found = directory_snapshots_.find({peer, token});
    if (found == directory_snapshots_.end() || found->second.generation != active_generation_ ||
        now >= found->second.expires) return Failure("listing_expired");
    auto page = Page(found->second.listing, offset, token);
    if (page.at("next") == "") directory_snapshots_.erase(found);
    else found->second.expires = now + std::chrono::seconds(30);
    return page;
  }
  const auto generation = active_generation_;
  auto listing = Directory(Text(message, "path"), [this, &peer, generation] { return !Current(peer, generation); });
  if (!listing.value("ok", false)) return listing;
  const bool paginated = message.value("pagination", Json{}) == 1;
  const auto token = paginated ? std::to_string(next_snapshot_++) : "";
  auto page = Page(listing, 0, token);
  if (paginated && page.at("next") != "") {
    const auto snapshots = std::count_if(directory_snapshots_.begin(), directory_snapshots_.end(),
        [&](const auto& entry) { return entry.first.first == peer; });
    if (snapshots >= 16) return Failure("busy");
    directory_snapshots_.emplace(std::make_pair(peer, token),
        DirectorySnapshot{std::move(listing), active_generation_, Clock::now() + std::chrono::seconds(30)});
  }
  return page;
}

void FileBrowser::Serve(const std::string& peer, const Json& message, HostPlatform sender, bool drag_only) {
  Json result;
  try {
    const auto op = Text(message, "op");
    if (drag_only && op != "prepare") throw std::runtime_error("browser_not_open");
    if (op == "list") result = DirectoryPage(peer, message);
    else if (op == "drop_directory" || op == "drag_sources") {
      const auto coordinate = [&](const char* key) {
        const auto& value = message.at(key);
        if (!value.is_number_integer() || value < INT32_MIN || value > INT32_MAX)
          throw std::runtime_error("invalid_request");
        return value.get<int>();
      };
      const int x = coordinate("x"), y = coordinate("y");
      if (op == "drag_sources") {
        if (!drag_sources_) throw std::runtime_error("unsupported");
        auto paths = Json::array();
        for (const auto& path : drag_sources_(x, y)) {
          if (!path.is_absolute() || paths.size() >= 256) throw std::runtime_error("invalid_path");
          paths.push_back(Utf8(path));
        }
        if (paths.dump().size() > 56000) throw std::runtime_error("too_many_files");
        result = {{"ok", true}, {"paths", std::move(paths)}};
      } else {
        if (!drop_directory_) throw std::runtime_error("unsupported");
        result = {{"ok", true}, {"destination", Utf8(ExistingDirectory(Utf8(drop_directory_(x, y))))}};
      }
    }
    else if (op == "list_cancel") {
      const auto [token, _] = ParseCursor(Text(message, "cursor"));
      directory_snapshots_.erase({peer, token});
      result = {{"ok", true}};
    }
    else if (op == "prepare") {
      const auto transfer_id = message.value("transfer_id", std::string{});
      if (!transfer_id.empty() && BatchCancelled(peer, transfer_id))
        throw std::runtime_error("cancelled");
      const auto destination = Text(message, "destination");
      auto drop = drop_downloads_.find({peer, message.value("transfer_id", std::string{})});
      if (drag_only && drop == drop_downloads_.end()) throw std::runtime_error("browser_not_open");
      if (drop != drop_downloads_.end() && (drop->second.generation != active_generation_ ||
          destination != Utf8(drop->second.destination) || !reserve_named_))
        throw std::runtime_error("invalid_path");
      const auto root = ExistingDirectory(destination);
      if (drop != drop_downloads_.end() && root != drop->second.destination) throw std::runtime_error("invalid_path");
      // Version 1 originally sent native relative paths. New senders declare
      // the generic format even if the peer handshake did not report an OS.
      char separator = '/';
      if (message.contains("directory_separator")) {
        if (Text(message, "directory_separator") != "/") throw std::runtime_error("invalid_request");
      } else if (sender == HostPlatform::Windows) separator = '\\';
      else if (sender == HostPlatform::Unknown) separator = '\0';
      const auto& items = message.at("items");
      if (!items.is_array() || items.empty() || items.size() > 64) throw std::runtime_error("invalid_request");
      for (const auto& item : items) {
        if (!Current(peer, active_generation_)) return;
        if (!item.at("file_id").is_number_unsigned()) throw std::runtime_error("invalid_request");
        const auto id = item.at("file_id").get<uint64_t>();
        if (id > UINT32_MAX) throw std::runtime_error("invalid_request");
        const auto relative = Text(item, "directory");
        std::string name;
        if (drop != drop_downloads_.end()) {
          if (id) name = Text(item, "name");
          const auto top = relative.empty() ? name : relative.substr(0, relative.find('/'));
          if (!drop->second.remaining || separator != '/' || !drop->second.roots.contains(top) ||
              (id && (name.empty() || name == "." || name == ".." || name.find_first_of("/\\") != name.npos)))
            throw std::runtime_error("invalid_request");
          --drop->second.remaining;
          drop->second.expires = Clock::now() + std::chrono::minutes(5);
        }
        auto dir = Destination(root, relative, separator);
        if (id && !(drop == drop_downloads_.end() ? reserve_(peer, static_cast<uint32_t>(id), dir)
                : reserve_named_(peer, static_cast<uint32_t>(id), dir, name)))
          throw std::runtime_error("directory_not_writable");
      }
      if (observe_) observe_(peer, message);
      result = {{"ok", true}};
    } else if (op == "cancel") {
      const auto& id = message.at("file_id");
      if (!id.is_number_unsigned() || id.get<uint64_t>() > UINT32_MAX || !id.get<uint32_t>())
        throw std::runtime_error("invalid_request");
      if (!cancel_ || !cancel_(peer, id.get<uint32_t>())) throw std::runtime_error("already_finished");
      result = {{"ok", true}, {"message", "cancelling"}};
    } else if (op == "cancel_batch") {
      const auto transfer_id = Text(message, "transfer_id");
      if (transfer_id.empty()) throw std::runtime_error("invalid_request");
      CancelUploadJob(peer, transfer_id);
      if (const auto ids = message.find("file_ids"); ids != message.end()) {
        if (!ids->is_array() || ids->size() > 4096) throw std::runtime_error("invalid_request");
        for (const auto& item : *ids) {
          if (!item.is_number_unsigned() || !item.get<uint64_t>() || item.get<uint64_t>() > UINT32_MAX)
            throw std::runtime_error("invalid_request");
          if (cancel_) cancel_(peer, item.get<uint32_t>());
        }
      }
      result = {{"ok", true}, {"message", "cancelling"}};
    } else if (op == "copy") {
      const auto& paths = message.at("paths");
      if (!paths.is_array() || paths.empty() || paths.size() > 256) throw std::runtime_error("invalid_request");
      std::vector<std::string> sources;
      for (const auto& path : paths) sources.push_back(Text(Json{{"path", path}}, "path"));
      Upload(peer, sources, Text(message, "destination"), true,
             message.contains("transfer_id") ? Text(message, "transfer_id") : "", {},
             message.value("file_results", Json{}) == true);
      result = {{"ok", true}, {"message", "queued"}};
    } else throw std::runtime_error("unsupported");
  } catch (const std::exception& error) { result = Failure(error.what()); }
  if (message.contains("transfer_id")) result["transfer_id"] = Text(message, "transfer_id");
  result["op"] = "reply"; result["id"] = message.at("id");
  SendMessage(peer, std::move(result));
}

void FileBrowser::Upload(const std::string& peer, const std::vector<std::string>& paths,
                         const std::string& destination, bool notify_peer, const std::string& transfer_id,
                         DropError drop_error, bool file_results) {
  std::vector<UploadItem> files;
  try {
    if (paths.empty() || paths.size() > 256 || destination.empty()) throw std::runtime_error("invalid_request");
    const bool windows_destination = HasWindowsDrive(destination) || destination.starts_with("\\\\");
    std::set<fs::path> visited;
    const auto add = [&](const fs::path& path, const fs::path& relative) {
      if (!visited.insert(path).second) return;
      if (files.size() >= 4096) throw std::runtime_error("too_many_files");
      const auto status = fs::symlink_status(path);
      if (fs::is_symlink(status)) throw std::runtime_error("symbolic_link");
      if (fs::is_directory(status)) files.push_back({0, "", WireDirectory(relative, windows_destination)});
      else if (fs::is_regular_file(status)) {
        std::ifstream input(path, std::ios::binary);
        if (!input) throw std::runtime_error("file_unreadable");
        files.push_back({file_transfer::Session::NextFileId(), Utf8(path),
                         WireDirectory(relative.parent_path(), windows_destination), fs::file_size(path)});
      } else throw std::runtime_error("unsupported_file");
    };
    // Validate the entire selection before creating remote folders or sending.
    for (const auto& source : paths) {
      auto path = PathFromUtf8(source);
      if (!path.is_absolute() || path.filename().empty()) throw std::runtime_error("invalid_path");
      add(path, path.filename());
      if (fs::is_directory(fs::symlink_status(path))) {
        for (const auto& entry : fs::recursive_directory_iterator(path)) {
          bool cancelled = false;
          {
            std::lock_guard lock(mutex_);
            if (stopping_ || generations_[peer] != active_generation_) return;
            cancelled = !transfer_id.empty() && cancelled_batches_.count({peer, transfer_id});
          }
          if (cancelled) {
            Report(peer, {{"ok", false}, {"error", "cancelled"}, {"status", "cancelled"}},
                   notify_peer, transfer_id);
            ClearBatchCancellation(peer, transfer_id);
            return;
          }
          add(entry.path(), entry.path().lexically_relative(path.parent_path()));
        }
      }
    }
    if (!transfer_id.empty() && BatchCancelled(peer, transfer_id)) {
      Report(peer, {{"ok", false}, {"error", "cancelled"}, {"status", "cancelled"}},
             notify_peer, transfer_id);
      ClearBatchCancellation(peer, transfer_id);
      return;
    }
    auto job = std::make_shared<UploadJob>();
    job->files = std::move(files); job->destination = destination; job->notify_peer = notify_peer;
    job->transfer_id = transfer_id;
    job->file_results = file_results;
    for (const auto& file : job->files) {
      if (file.id) ++job->file_count;
      job->total_bytes += file.size;
    }
    if (!transfer_id.empty()) upload_jobs_[{peer, transfer_id}] = job;
    if (!notify_peer && observe_)
      observe_(peer, {{"op", "plan"}, {"transfer_id", transfer_id},
                      {"file_count", job->file_count}, {"total_bytes", job->total_bytes}});
    job->drop_error = std::move(drop_error);
    UploadNext(peer, job);
  } catch (const std::exception& error) {
    if (!transfer_id.empty() && BatchCancelled(peer, transfer_id)) {
      Report(peer, {{"ok", false}, {"error", "cancelled"}, {"status", "cancelled"}},
             notify_peer, transfer_id);
      ClearBatchCancellation(peer, transfer_id);
      return;
    }
    if (!notify_peer) Report(peer, Failure(error.what()), false, transfer_id);
    throw;
  }
}

void FileBrowser::UploadNext(const std::string& peer, const std::shared_ptr<UploadJob>& job) {
  if (!Current(peer, active_generation_)) return;
  if (!job->transfer_id.empty() && (job->cancelled || BatchCancelled(peer, job->transfer_id))) {
    job->cancelled = true;
    for (size_t index = 0; index < job->next; ++index) {
      const auto id = job->files[index].id;
      if (id && cancel_) cancel_(peer, id);
    }
    Report(peer, {{"ok", false}, {"error", "cancelled"}, {"status", "cancelled"}},
           job->notify_peer, job->transfer_id);
    upload_jobs_.erase({peer, job->transfer_id});
    ClearBatchCancellation(peer, job->transfer_id);
    return;
  }
  if (job->next == job->files.size()) {
    Report(peer, {{"ok", true}, {"message", "queued"}}, job->notify_peer, job->transfer_id);
    if (!job->transfer_id.empty()) {
      upload_jobs_.erase({peer, job->transfer_id});
      ClearBatchCancellation(peer, job->transfer_id);
    }
    return;
  }
  const auto start = job->next;
  Json items = Json::array();
  size_t bytes = job->destination.size();
  while (job->next < job->files.size() && items.size() < 32) {
    const auto& file = job->files[job->next];
    Json item{{"file_id", file.id}, {"directory", file.directory}};
    if (file.id && !job->transfer_id.empty()) {
      item["name"] = Utf8(PathFromUtf8(file.path).filename());
      item["size"] = file.size;
    }
    const auto size = item.dump().size();
    if (!items.empty() && bytes + size > 44000) break;
    bytes += size; items.push_back(std::move(item)); ++job->next;
  }
  const auto end = job->next;
  // Only one preparation batch per operation is in flight. Large folder
  // copies do not exhaust pending requests or reserve thousands of paths.
  Request(peer, {{"op", "prepare"}, {"destination", job->destination}, {"directory_separator", "/"}, {"items", items},
                 {"transfer_id", job->transfer_id}, {"file_count", job->file_count},
                 {"total_bytes", job->total_bytes}},
      [this, peer, job, start, end](const Json& reply) {
        if (!job->transfer_id.empty() && (job->cancelled || BatchCancelled(peer, job->transfer_id))) {
          job->cancelled = true;
          UploadNext(peer, job);
          return;
        }
        if (!reply.value("ok", false)) {
          if (job->drop_error) job->drop_error();
          Report(peer, reply, job->notify_peer, job->transfer_id);
          if (!job->transfer_id.empty()) {
            upload_jobs_.erase({peer, job->transfer_id});
            ClearBatchCancellation(peer, job->transfer_id);
          }
          return;
        }
        for (auto index = start; index < end; ++index) {
          if (!Current(peer, active_generation_)) return;
          const auto& file = job->files[index];
          if (!file.id) continue;
          const auto token = job->notify_peer && !job->file_results ? std::string{} : job->transfer_id;
          if (enqueue_(peer, file.path, file.id, token, job->notify_peer)) continue;
          // A file may disappear after scanning. Preserve the other members of a tracked copy.
          if (job->file_results) {
            SendMessage(peer, {{"op", "file_result"}, {"id", next_id_++}, {"file_id", file.id},
                               {"transfer_id", job->transfer_id}, {"status", "failed"}});
          } else if (!job->notify_peer && observe_ && !token.empty()) {
            observe_(peer, {{"op", "enqueue_failed"}, {"transfer_id", token}, {"file_id", file.id},
                            {"name", Utf8(PathFromUtf8(file.path).filename())}, {"size", file.size}});
          } else {
            if (job->drop_error) job->drop_error();
            Report(peer, Failure("file_unreadable"), job->notify_peer, job->transfer_id);
            return;
          }
        }
        UploadNext(peer, job);
      });
}

bool FileBrowser::BatchCancelled(const std::string& peer, const std::string& transfer_id) {
  if (transfer_id.empty()) return false;
  std::lock_guard lock(mutex_);
  return cancelled_batches_.count({peer, transfer_id}) != 0;
}

bool FileBrowser::CancelUploadJob(const std::string& peer, const std::string& transfer_id) {
  const auto key = std::make_pair(peer, transfer_id);
  const auto found = upload_jobs_.find(key);
  if (found == upload_jobs_.end()) return false;
  const auto job = found->second.lock();
  if (!job) {
    upload_jobs_.erase(found);
    return false;
  }
  job->cancelled = true;
  for (size_t index = 0; index < job->next; ++index) {
    const auto id = job->files[index].id;
    if (id && cancel_) cancel_(peer, id);
  }
  return true;
}

void FileBrowser::ClearBatchCancellation(const std::string& peer, const std::string& transfer_id) {
  std::lock_guard lock(mutex_);
  cancelled_batches_.erase({peer, transfer_id});
}

}  // namespace crossdesk
