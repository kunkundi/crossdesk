#include "mobile_file_browser.h"

#include "file_transfer_core.h"
#include <nlohmann/json.hpp>
#include <deque>
#include <set>
#include <stdexcept>

namespace crossdesk::mobile_controller {
namespace {
using Json = nlohmann::json;
using Clock = MobileFileBrowser::Clock;
constexpr size_t kMaxFrame = 60000;
constexpr auto kTimeout = std::chrono::seconds(12);

std::string Text(const Json& object, const char* key) {
  auto text = object.at(key).get<std::string>();
  if (text.size() > 4096 || text.find('\0') != text.npos) throw std::invalid_argument(key);
  return text;
}
uint32_t Id(const Json& field) {
  if (!field.is_number_unsigned() || field == 0 || field > UINT32_MAX)
    throw std::invalid_argument("id");
  return field.get<uint32_t>();
}
std::string Child(const std::string& path, const std::string& name) {
  if (path == "@roots") return name;
  const bool windows = (path.size() > 1 && path[1] == ':') || path.rfind("\\\\", 0) == 0;
  if (path.empty() || name.empty() || name == "." || name == ".." ||
      name.find('/') != name.npos || (windows && name.find('\\') != name.npos))
    throw std::invalid_argument("name");
  if (path.back() == '/' || (windows && path.back() == '\\')) return path + name;
  return path + (windows ? "\\" : "/") + name;
}
}  // namespace

struct MobileFileBrowser::State {
  State(file_transfer::Session& session, Send sender, Event notify)
      : files(session), send(std::move(sender)), event(std::move(notify)) {}
  file_transfer::Session& files;
  Send send;
  Event event;
  bool supported = false;
  uint32_t serial = 0, listing = 0, copy = 0;
  Clock::time_point list_deadline, copy_deadline;
  std::string path, cursor, transfer;
  size_t offset = 0, total = 0;
  std::set<std::string> selected;
  std::deque<std::pair<std::string, std::string>> remaining;

  uint32_t Next() {
    if (++serial == 0) ++serial;
    return serial;
  }
  bool SendFrame(Json message) {
    message["type"] = "file_browser";
    message["version"] = 1;
    const auto bytes = message.dump();
    return bytes.size() <= kMaxFrame && send(bytes);
  }
  void Status(const char* state) { event(Json{{"state", state}}.dump()); }
  void EndList() {
    listing = 0;
    if (!cursor.empty()) SendFrame({{"op", "list_cancel"}, {"id", Next()}, {"cursor", cursor}});
    cursor.clear();
  }
  void ListPage() {
    listing = Next();
    list_deadline = Clock::now() + kTimeout;
    Json request{{"op", "list"}, {"id", listing}, {"path", path}, {"pagination", 1}};
    if (!cursor.empty()) request["cursor"] = cursor;
    if (!SendFrame(std::move(request))) { EndList(); Status("error"); }
  }
  void Page(const Json& page) {
    if (page.at("ok") != true) throw std::invalid_argument("list");
    const auto& entries = page.at("entries");
    const auto directory = Text(page, "path");
    auto parent = Text(page, "parent");
    const auto next = page.value("next", std::string{});
    if (!offset) {
      path = directory;
      total = page.value("total", entries.size());
    }
    if (directory.empty() || directory != path || !entries.is_array() || entries.size() > 2000 ||
        (page.contains("offset") && !page["offset"].is_number_unsigned()) ||
        (page.contains("total") && !page["total"].is_number_unsigned()) ||
        (!next.empty() && next == cursor) ||
        page.value("offset", offset) != offset || page.value("total", total) != total ||
        offset > total || entries.size() > total - offset || next.size() > 64 ||
        page.value("truncated", false) != !next.empty() ||
        (next.empty() ? offset + entries.size() != total : entries.empty() || offset + entries.size() >= total))
      throw std::invalid_argument("page");
    if (parent == path) parent = "@roots";
    Json rows = Json::array();
    for (const auto& item : entries) {
      if (item.value("link", false)) continue;
      const auto name = Text(item, "name");
      const auto folder = item.at("directory").get<bool>();
      if (name.empty() || (path == "@roots" && !folder)) continue;
      rows.push_back({{"name", name}, {"directory", folder}, {"size", item.value("size", uint64_t{})}});
    }
    event(Json{{"state", "page"}, {"path", path}, {"parent", parent}, {"append", offset != 0},
               {"more", !next.empty()}, {"entries", std::move(rows)}}.dump());
    offset += entries.size();
    cursor = next;
    listing = 0;
    if (!cursor.empty()) ListPage();
  }
  void FinishCopy(bool accepted) {
    copy = 0;
    selected.clear();
    remaining.clear();
    transfer.clear();
    Status(accepted ? "queued" : "failed");
  }
  void Download(const std::string& directory, const Json& names) {
    if (copy) return;
    if (directory == "@roots" || !names.is_array() || names.empty() || names.size() > 256)
      throw std::invalid_argument("selection");
    std::set<std::string> seen;
    for (const auto& value : names) {
      const auto name = value.get<std::string>();
      auto source = Child(directory, name);
      if (source.size() > 4096 || source.find('\0') != source.npos) throw std::invalid_argument("path");
      if (seen.emplace(name).second) remaining.emplace_back(name, std::move(source));
    }
    NextCopy();
  }
  void NextCopy() {
    // The protocol caps control frames by bytes as well as by item count.
    // Long paths can exceed that limit even with a valid selection.
    Json paths = Json::array();
    size_t bytes = 0;
    while (!remaining.empty()) {
      const auto& [name, path] = remaining.front();
      const auto size = Json(path).dump().size() + 1;
      if (!paths.empty() && bytes + size > kMaxFrame - 512) break;
      bytes += size;
      selected.insert(name);
      paths.push_back(path);
      remaining.pop_front();
    }
    copy = Next();
    transfer = "mobile-" + std::to_string(copy);
    copy_deadline = Clock::now() + kTimeout;
    // The desktop echoes destination in prepare. Never disclose a local directory.
    if (!SendFrame({{"op", "copy"}, {"id", copy}, {"paths", std::move(paths)},
                    {"destination", transfer}, {"transfer_id", transfer}, {"file_results", true}}))
      FinishCopy(false);
  }
  void Prepare(const Json& request, uint32_t id) {
    bool accepted = false;
    std::map<uint32_t, std::string> batch;
    const bool ours = copy && request.value("transfer_id", Json{}) == transfer;
    if (ours) {
      try {
        const auto& items = request.at("items");
        if (request.at("destination") != transfer || !items.is_array() || items.empty() || items.size() > 64)
          throw std::invalid_argument("items");
        for (const auto& item : items) {
          const auto name = Text(item, "name");
          if (item.at("directory") != "" || !selected.erase(name) ||
              !batch.emplace(Id(item.at("file_id")), name).second)
            throw std::invalid_argument("item");
        }
        accepted = files.ReserveDownloads(transfer, batch);
      } catch (const std::exception&) { accepted = false; }
    }
    const bool sent = SendFrame({{"op", "reply"}, {"id", id}, {"ok", accepted}});
    if (!ours) return;
    if (accepted && !sent)
      for (const auto& [wire, _] : batch) files.FailDownload(transfer, wire);
    if (!accepted || !sent) FinishCopy(false);
    else if (!selected.empty()) copy_deadline = Clock::now() + kTimeout;
    else if (!remaining.empty()) NextCopy();
    else FinishCopy(true);
  }
};

MobileFileBrowser::MobileFileBrowser(file_transfer::Session& files, Send send, Event event)
    : state_(new State{files, std::move(send), std::move(event)}) {}
MobileFileBrowser::~MobileFileBrowser() = default;

void MobileFileBrowser::SetSupported(bool supported) {
  if (!supported && state_->supported) Pause();
  state_->supported = supported;
}
void MobileFileBrowser::Pause() {
  auto& s = *state_;
  if (s.listing) { s.EndList(); s.Status("error"); }
  if (s.copy) s.FinishCopy(false);
}
void MobileFileBrowser::Command(std::string_view request) {
  auto& s = *state_;
  const auto command = Json::parse(request, nullptr, false);
  if (command.is_object() && command.value("close", Json{}) == true) {
    s.EndList();
    return;
  }
  if (!s.supported) { s.Status("unsupported"); return; }
  try {
    auto directory = Text(command, "path");
    if (command.contains("names")) { s.Download(directory, command.at("names")); return; }
    if (command.contains("folder")) directory = Child(directory, Text(command, "folder"));
    s.EndList();
    s.path = std::move(directory);
    s.offset = 0;
    s.ListPage();
  } catch (const std::exception&) {
    if (command.contains("names")) s.FinishCopy(false);
    else s.Status("error");
  }
}
bool MobileFileBrowser::MayHandle(std::string_view bytes) {
  if (bytes.size() > kMaxFrame || bytes.find("\"file_browser\"") == bytes.npos) return false;
  // A device name or other control payload can also contain this literal.
  if (bytes.find("\"type\":\"file_browser\"") != bytes.npos) return true;
  auto message = Json::parse(bytes, nullptr, false);
  return message.is_object() && message.value("type", Json{}) == "file_browser";
}
void MobileFileBrowser::Handle(std::string_view bytes) {
  if (bytes.size() > kMaxFrame) return;
  auto& s = *state_;
  const auto message = Json::parse(bytes, nullptr, false);
  if (!message.is_object() || message.value("type", Json{}) != "file_browser" ||
      message.value("version", Json{}) != 1) return;
  try {
    const auto id = Id(message.at("id"));
    const auto op = Text(message, "op");
    if (op == "reply" && id == s.listing) {
      try { s.Page(message); }
      catch (const std::exception&) { s.EndList(); s.Status("error"); }
    } else if (op == "prepare") {
      s.Prepare(message, id);
    } else if (op == "file_result") {
      const auto status = Text(message, "status");
      if (status == "failed" || status == "cancelled")
        s.files.FailDownload(Text(message, "transfer_id"), Id(message.at("file_id")));
    } else if (s.copy && ((op == "reply" && id == s.copy) ||
               (op == "notice" && message.value("transfer_id", Json{}) == s.transfer)) &&
               message.at("ok") == false) {
      s.FinishCopy(false);
    }
  } catch (const std::exception&) { /* Ignore malformed or unrelated control messages. */ }
}
void MobileFileBrowser::Tick(Clock::time_point now) {
  auto& s = *state_;
  if (s.listing && now >= s.list_deadline) { s.EndList(); s.Status("error"); }
  if (s.copy && now >= s.copy_deadline) s.FinishCopy(false);
}

}  // namespace crossdesk::mobile_controller
