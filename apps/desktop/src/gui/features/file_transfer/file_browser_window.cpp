#include "features/file_transfer/file_browser_window.h"

#include <algorithm>
#include <any>
#include <cctype>
#include <climits>
extern unsigned char fa_solid_900_ttf[];
extern unsigned int fa_solid_900_ttf_len;
#include "ui/model_update.h"
#include "ui/progress_text.h"
#include "ui/ui_theme.h"
#include "localization.h"
#if defined(__APPLE__)
#include "platform/macos/gui/tray/mac_tray.h"
#include "platform/window_drag.h"
#elif defined(__OHOS__)
#include "platform/harmony/gui/window_state.h"
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "platform/windows/gui/stream_titlebar.h"
#endif

namespace crossdesk {
namespace {
slint::SharedString S(std::string_view value) { return slint::SharedString(value); }
std::string Size(uint64_t bytes) { return FormatFileSize(bytes, 1); }
bool IsWindowsPath(const std::string& path) {
  return (path.size() > 1 && std::isalpha(static_cast<unsigned char>(path[0])) &&
          path[1] == ':') || path.starts_with("\\\\");
}
std::string Join(const std::string& parent, const std::string& name) {
  const bool windows = IsWindowsPath(parent);
  if (parent.empty() || parent.back() == '/' || (windows && parent.back() == '\\'))
    return parent + name;
  return parent + (windows ? "\\" : "/") + name;
}
std::string Name(const std::string& path) {
  const auto slash = path.find_last_of(IsWindowsPath(path) ? "/\\" : "/");
  return slash == std::string::npos || slash == path.size() - 1 ? path : path.substr(slash + 1);
}
bool Matches(const std::string& text, const std::string& filter) {
  return std::search(text.begin(), text.end(), filter.begin(), filter.end(),
      [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); }) != text.end();
}
bool HasResumeState(const FileTransferManager::FileTransferState::FileTransferInfo& task) {
  return task.resumable || task.can_restart || task.verifying;
}
}
std::string FileBrowserWindow::Tr(const char* chinese, const char* english) const {
  return language_ == 0 || language_ == 3 ? chinese : english;
}
FileBrowserWindow::FileBrowserWindow(FileTransferManager& transfers, std::string remote,
    bool controller, int language)
    : transfers_(transfers), remote_(std::move(remote)),
      connection_generation_(transfers_.browser().Generation(remote_)),
      controller_(controller), language_(language) {
  transfers_.browser().TakeEvents(remote_);
  window_->window().window_handle().register_font_from_data(
      fa_solid_900_ttf, fa_solid_900_ttf_len);
  // Resolve the native frame at its final size while it is still hidden.
  // Otherwise show() applies the preferred size after we have centered it.
  window_->window().set_size(slint::LogicalSize({900, 620}));
  UpdateActionLabels(language);
  SetPeerName("");
  window_->set_local_entries(panes_[0].rows); window_->set_local_tree(panes_[0].tree);
  window_->set_remote_entries(panes_[1].rows); window_->set_remote_tree(panes_[1].tree);
  window_->set_tasks(tasks_);
#ifdef __OHOS__
  window_->set_local_folder_picker(true);
#endif
  window_->on_navigate([this](bool remote, slint::SharedString path) {
#ifdef __OHOS__
    // Only a local user action may launch the system picker. A peer listing
    // and a tree expansion must never request access on the user's behalf.
    if (!remote && (path == "@roots" || path == "/")) {
      window_->set_local_path(S(panes_[0].path));
      if (!SessionConnected() || window_->get_drag_active()) return;
      PickHarmonyFolder(window_->window(), [this, owner = std::weak_ptr(window_owner_)](
          std::optional<std::string> folder) {
        if (owner.expired() || !Visible() || !SessionConnected()) return;
        if (!folder) {
          Notice(Tr("无法打开文件夹选择器，请重试。", "Cannot open the folder picker. Try again."), true);
        } else if (!folder->empty()) {
          Navigate(false, *folder, Navigation::PickedFolder);
        }
      });
      return;
    }
#endif
    Navigate(remote, std::string(path));
  });
  window_->on_refresh([this](bool remote) { Navigate(remote, panes_[remote].path); });
  window_->on_up([this](bool remote) { Navigate(remote, panes_[remote].parent); });
  window_->on_filter([this](bool remote, slint::SharedString filter) {
    auto& pane = panes_[remote]; pane.filter = std::string(filter); pane.selected.clear(); UpdatePane(remote);
  });
  window_->on_sort([this](bool remote, int column) {
    auto& pane = panes_[remote];
    if (column < 0 || column > 2 || pane.busy || !pane.loaded ||
        !pane.error.empty() || window_->get_drag_active()) return;
    const auto sort_column = static_cast<SortColumn>(column);
    pane.sort_descending = pane.sort_column == sort_column ? !pane.sort_descending
        : sort_column != SortColumn::Name;
    pane.sort_column = sort_column;
    SortEntries(pane);
    UpdatePane(remote);
  });
  window_->on_toggle_hidden([this](bool remote) {
    auto& pane = panes_[remote]; pane.show_hidden = !pane.show_hidden;
    pane.selected.clear(); UpdatePane(remote); UpdateTree(remote);
  });
  window_->on_select_entry([this](bool remote, int index) {
    auto& pane = panes_[remote];
    if (index < 0 || index >= static_cast<int>(pane.rows->row_count())) return;
    auto row = *pane.rows->row_data(index);
    if (row.link) return;
    SelectSource(remote);
    const std::string path(row.path);
    if (!pane.selected.erase(path)) pane.selected.insert(path);
    UpdatePane(remote);
  });
  window_->on_select_all([this](bool remote) {
    SelectSource(remote);
    auto& pane = panes_[remote];
    bool all = true;
    for (size_t i = 0; i < pane.rows->row_count(); ++i) {
      const auto row = *pane.rows->row_data(i);
      if (!row.link && !pane.selected.count(std::string(row.path))) all = false;
    }
    for (size_t i = 0; i < pane.rows->row_count(); ++i) {
      const auto row = *pane.rows->row_data(i);
      if (all) pane.selected.erase(std::string(row.path));
      else if (!row.link) pane.selected.insert(std::string(row.path));
    }
    UpdatePane(remote);
  });
  window_->on_clear_selection([this] {
    if (window_->get_drag_active()) return;
    for (int side = 0; side < 2; ++side) {
      panes_[side].selected.clear();
      UpdatePane(side);
    }
  });
  window_->on_open_entry([this](bool remote, int index) {
    auto& pane = panes_[remote];
    if (index < 0 || index >= static_cast<int>(pane.rows->row_count())) return;
    const auto row = *pane.rows->row_data(index);
    if (row.directory) OpenDirectory(remote, std::string(row.path));
  });
  window_->on_open_directory([this](bool remote, slint::SharedString path) {
    OpenDirectory(remote, std::string(path));
  });
  window_->on_tree_open([this](bool remote, int index) {
    const auto& pane = panes_[remote];
    if (index >= 0 && index < static_cast<int>(pane.tree->row_count()))
      Navigate(remote, std::string(pane.tree->row_data(index)->path));
  });
  window_->on_tree_toggle([this](bool remote, int index) {
    auto& pane = panes_[remote];
    if (index < 0 || index >= static_cast<int>(pane.tree->row_count())) return;
    const std::string path(pane.tree->row_data(index)->path);
    if (!pane.expanded.erase(path)) {
      pane.expanded.insert(path);
      if (!pane.directories.count(path)) Navigate(remote, path, Navigation::ExpandTree);
    }
    UpdateTree(remote);
  });
  window_->on_drag_data([this](bool remote, slint::SharedString path, int) {
    return MakeDragData(remote, std::string(path));
  });
  window_->on_drag_state([this](const slint::DataTransfer& data, bool active) {
    if (!active) { CancelDrag(); return; }
    const auto value = data.user_data();
    const auto stored = std::any_cast<std::shared_ptr<DragPayload>>(&value);
    if (!stored || !*stored) return;
    const auto payload = DropPayload(!(*stored)->remote, data);
    if (!payload) return;
    window_->set_drag_active(true);
    window_->set_drag_count(static_cast<int>(payload->paths->size()));
    SelectSource(payload->remote);
    panes_[payload->remote].selected = {payload->paths->begin(), payload->paths->end()};
    UpdatePane(payload->remote);
  });
  window_->on_can_drop([this](bool remote, const slint::DataTransfer& data) {
    return static_cast<bool>(DropPayload(remote, data));
  });
  window_->on_dropped([this](bool remote, const slint::DataTransfer& data) {
    const auto payload = DropPayload(remote, data);
    if (!payload) return false;
    // The drag owns a snapshot of both directories and its selected paths.
    // Consume before queueing so repeated release events cannot send twice.
    payload->consumed = true;
    return QueueTransfer(payload->remote, *payload->paths, payload->target_directory);
  });
  window_->on_cancel_drag([this] { CancelDrag(); });
  window_->on_transfer([this](bool download) { Transfer(download); });
  window_->on_toggle_task([this](int row) {
    const auto id = static_cast<uint32_t>(row);
    if (!expanded_tasks_.erase(id)) expanded_tasks_.insert(id);
    next_sync_ = {};
  });
  window_->on_cancel_task([this](int id) { transfers_.CancelBrowserTransfer(remote_, static_cast<uint32_t>(id)); });
  window_->on_resume_task([this](int id, bool restart) {
    if (!SessionConnected()) { Notice(Error("disconnected"), true); return; }
    if (window_->get_waiting_for_controller()) { Notice(Error("browser_not_open"), true); return; }
    if (!transfers_.ResumeTransfer(remote_, static_cast<uint32_t>(id), restart))
      Notice(Tr("暂时无法传输，请查看任务状态后重试。", "Check the transfer status and try again."), true);
    else
      Notice(restart ? Tr("已请求从头重传", "Restart requested") : Tr("已请求续传", "Resume requested"), false);
    next_sync_ = {};
  });
  window_->on_discard_task([this](int id) {
    transfers_.DiscardTransfer(remote_, static_cast<uint32_t>(id));
    next_sync_ = {};
  });
  window_->on_clear_finished([this] {
    using Status = FileTransferManager::FileTransferState::FileTransferStatus;
    for (const auto& [id, task] : history_)
      if (!task.parent_id && !HasResumeState(task) &&
          (task.status == Status::Completed || task.status == Status::Failed || task.status == Status::Cancelled))
        dismissed_.insert(id);
    next_sync_ = {};
  });
  window_->window().on_close_requested([this] {
    if (!window_->get_close_prompt_open()) {
      CancelDrag();
      if (should_confirm_close_ && should_confirm_close_() && SessionConnected())
        window_->set_close_prompt_open(true);
      else
        Close(false);
    }
    return slint::CloseRequestResponse::KeepWindowShown;
  });
  window_->on_confirm_close([this](bool dont_ask_again) { Close(dont_ask_again); });
  Navigate(false, ""); Navigate(true, "");
}

void FileBrowserWindow::SetStandaloneCloseHandler(std::function<bool()> should_confirm,
                                                  std::function<void(bool)> disconnect) {
  should_confirm_close_ = std::move(should_confirm);
  disconnect_ = std::move(disconnect);
}

void FileBrowserWindow::Close(bool dont_ask_again) {
  show_pending_ = false;
  window_->hide();
  if (disconnect_ && SessionConnected()) disconnect_(dont_ask_again);
}

void FileBrowserWindow::SetTheme(ThemePreference preference) {
  ui_theme::Apply(window_, preference);
#if defined(_WIN32)
  ConfigureWindowsNativeTitlebar(window_);
#endif
}

void FileBrowserWindow::SetPeerName(const std::string& name) {
  const auto text = S(name.empty() ? Tr("远端设备", "Remote device") : name);
  if (window_->get_peer_name() != text) window_->set_peer_name(text);
}
void FileBrowserWindow::UpdateActionLabels(int language) {
  language_ = language;
  window_->set_chinese(language == 0 || language == 3);
  const auto& controller = localization::Literal("控制端", language);
  const auto& host = localization::Literal("被控端", language);
  window_->set_local_role(S(controller_ ? controller : host));
  window_->set_remote_role(S(controller_ ? host : controller));
  window_->set_waiting_title(S(localization::Literal("等待控制端打开文件传输", language)));
  window_->set_waiting_instruction(S(localization::Literal(
      "请让控制端展开远控窗口的工具栏，点击文件夹按钮。", language)));
  window_->set_waiting_detail(S(localization::Literal(
      "本次连接只需打开一次，无需指定接收目录。", language)));
  window_->set_waiting_status(S(localization::Literal("控制端打开文件传输后即可发送", language)));
  window_->set_still_waiting_text(S(localization::Literal("控制端尚未打开文件传输", language)));
  window_->set_refresh_controller_text(S(localization::Literal("刷新控制端目录", language)));
  window_->set_retry_text(S(localization::Literal("重试", language)));
  window_->set_send_local_text(S(localization::Literal("发送到本机", language)));
  window_->set_send_remote_text(S(localization::Literal(controller_ ? "发送到远端" : "发送到控制端", language)));
  window_->set_clear_completed_text(S(localization::Literal("清除已完成", language)));
  window_->set_open_directory_text(S(localization::Literal("打开目录", language)));
  window_->set_close_title(S(localization::Literal("关闭文件传输窗口？", language)));
  window_->set_close_warning(S(localization::Literal(
      "关闭后将断开连接，并取消正在传输和排队的任务。", language)));
  window_->set_dont_ask_again_text(S(localization::Literal("下次不再提示", language)));
  window_->set_cancel_text(S(localization::Literal("取消", language)));
  window_->set_disconnect_text(S(localization::Literal("断开连接", language)));
}
bool FileBrowserWindow::PresentsResult(uint32_t id,
    FileTransferManager::FileTransferState::FileTransferStatus status) const {
  using Status = FileTransferManager::FileTransferState::FileTransferStatus;
  if (!PresentsTransfers() ||
      (status != Status::Completed && status != Status::Failed && status != Status::Cancelled))
    return false;
  const auto task = history_.find(id);
  return task != history_.end() && task->second.status == status &&
      (window_->get_tasks_expanded() || dismissed_.count(id));
}
void FileBrowserWindow::Show(bool expand_tasks) {
  if (expand_tasks) window_->set_tasks_expanded(true);
  if (!Tick()) return;
  if (Visible()) {
    window_->window().set_minimized(false);
#if defined(__APPLE__)
    MacActivateWindow(window_->window().appkit_view());
#elif defined(_WIN32)
    SetForegroundWindow(window_->window().win32_hwnd());
#endif
  } else {
    show_pending_ = true;
    ShowWhenReady();
  }
  if (!panes_[1].busy && (window_->get_waiting_for_controller() || !panes_[1].error.empty()))
    Navigate(true, panes_[1].path);
}
void FileBrowserWindow::ShowWhenReady() {
  if (!show_pending_ || !NativeWindowReady(window_->window())) return;
#if defined(__APPLE__)
  if (!ConfigureOpaqueWindowChrome(window_->window().appkit_view())) return;
#elif defined(_WIN32)
  ConfigureWindowsNativeTitlebar(window_);
#endif
  auto& window = window_->window();
  if (!window.is_fullscreen() && !window.is_maximized()) {
    const auto display = window_work_area::DisplayOf(window);
    if (const auto area = window_work_area::Query(display, window.scale_factor())) {
      auto size = window_work_area::CurrentSize(window);
      if (size.width <= 0 || size.height <= 0) size = {900, 620};
      fit_.Remember(display, *area);
      fit_.Fit(window_, *area, size, &window);
    }
  }
  show_pending_ = false;
  window_->show();
}
void FileBrowserWindow::OpenDirectory(bool remote, const std::string& path) {
  const auto& pane = panes_[remote];
  if (!SessionConnected() || !pane.loaded || pane.busy || !pane.error.empty() ||
      window_->get_drag_active()) return;
  // Resolve the menu target by path, never by a row index that can change.
  const auto entry = std::find_if(pane.entries.begin(), pane.entries.end(), [&](const auto& item) {
    return item.row.directory && std::string_view(item.row.path) == path;
  });
  if (entry != pane.entries.end()) Navigate(remote, path);
}
void FileBrowserWindow::Navigate(bool remote, const std::string& path, Navigation action) {
  const bool tree = action == Navigation::ExpandTree;
  if (window_->get_drag_active()) CancelDrag();
  if (remote && !transfers_.BrowserConnected(remote_)) { Notice(Error("disconnected"), true); return; }
  auto& pane = panes_[remote];
  for (auto it = requests_.begin(); it != requests_.end();) {
    if (it->second.remote == remote && it->second.tree == tree &&
        (!tree || it->second.path == path)) {
      transfers_.browser().CancelList(remote_, it->first);
      it = requests_.erase(it);
    } else ++it;
  }
  const auto id = transfers_.ListBrowserDirectory(remote_, path, !remote);
  requests_[id] = {remote, tree, path, action == Navigation::PickedFolder};
  if (!tree) {
    pane.request = id; pane.busy = true; pane.error.clear(); pane.loading.clear();
    pane.selected.clear(); UpdatePane(remote);
  }
}
void FileBrowserWindow::SortEntries(Pane& pane) {
  std::sort(pane.entries.begin(), pane.entries.end(), [&](const Entry& a, const Entry& b) {
    // Folder grouping and unknown dates stay consistent in either direction.
    if (a.row.directory != b.row.directory) return a.row.directory;
    int order = 0;
    if (pane.sort_column == SortColumn::Modified) {
      const bool a_known = a.modified_ms.has_value() || !a.modified.empty();
      const bool b_known = b.modified_ms.has_value() || !b.modified.empty();
      if (a_known != b_known) return a_known;
      if (a.modified_ms && b.modified_ms)
        order = *a.modified_ms < *b.modified_ms ? -1 : *a.modified_ms > *b.modified_ms ? 1 : 0;
      else order = a.modified.compare(b.modified);
    } else if (pane.sort_column == SortColumn::Size && !a.row.directory) {
      order = a.bytes < b.bytes ? -1 : a.bytes > b.bytes ? 1 : 0;
    }
    if (!order) order = a.name_key.compare(b.name_key);
    if (!order) order = std::string_view(a.row.name).compare(std::string_view(b.row.name));
    if (!order) order = std::string_view(a.row.path).compare(std::string_view(b.row.path));
    return pane.sort_descending ? order > 0 : order < 0;
  });
}
void FileBrowserWindow::UpdatePane(bool remote) {
  auto& pane = panes_[remote];
  std::vector<ui::BrowserEntry> rows;
  size_t selectable = 0;
  rows.reserve(pane.entries.size());
  for (const auto& item : pane.entries) {
    auto entry = item.row;
    if (!pane.show_hidden && std::string(entry.name).starts_with('.')) continue;
    if (!Matches(std::string(entry.name), pane.filter)) continue;
    entry.selected = pane.selected.count(std::string(entry.path));
    if (!entry.link) ++selectable;
    rows.push_back(std::move(entry));
  }
  ui::UpdateModelRows(*pane.rows, std::move(rows));
  const auto summary = pane.busy
      ? pane.loading.empty() ? Tr("正在读取目录…", "Loading folder…") : pane.loading
      : std::to_string(pane.rows->row_count()) + Tr(" 项", " items");
  const bool up = pane.loaded && !pane.parent.empty() && pane.path != pane.parent;
  const bool all = selectable > 0 && pane.selected.size() == selectable;
  if (remote) {
    window_->set_remote_sort_column(static_cast<int>(pane.sort_column));
    window_->set_remote_sort_descending(pane.sort_descending);
    window_->set_remote_current_path(S(pane.path));
    window_->set_remote_filter(S(pane.filter));
    window_->set_remote_hidden(pane.show_hidden);
    window_->set_remote_busy(pane.busy); window_->set_remote_status(S(summary));
    window_->set_remote_error(S(pane.error)); window_->set_remote_up(up);
    window_->set_remote_selected(static_cast<int>(pane.selected.size())); window_->set_remote_all(all);
  } else {
    window_->set_local_sort_column(static_cast<int>(pane.sort_column));
    window_->set_local_sort_descending(pane.sort_descending);
    window_->set_local_current_path(S(pane.path));
    window_->set_local_filter(S(pane.filter));
    window_->set_local_hidden(pane.show_hidden);
    window_->set_local_busy(pane.busy); window_->set_local_status(S(summary));
    window_->set_local_error(S(pane.error)); window_->set_local_up(up);
    window_->set_local_selected(static_cast<int>(pane.selected.size())); window_->set_local_all(all);
  }
  UpdateAvailability();
}

void FileBrowserWindow::UpdateTree(bool remote) {
  auto& pane = panes_[remote];
  std::vector<ui::BrowserTreeEntry> rows;
  const auto append = [&](auto&& self, const std::string& path, const std::string& name, int depth) -> void {
    if (depth > 24) return;
    const bool expanded = pane.expanded.count(path);
    rows.push_back({S(name), S(path), depth, expanded, pane.path == path});
    if (expanded) {
      const auto it = pane.directories.find(path);
      if (it != pane.directories.end())
        for (const auto& entry : it->second)
          if (entry.directory && !entry.link && (pane.show_hidden || !std::string(entry.name).starts_with('.')))
            self(self, std::string(entry.path), std::string(entry.name), depth + 1);
    }
  };
  if (!pane.home.empty()) append(append, pane.home, Tr("主目录", "Home"), 0);
  const auto append_folder = [&](const std::string& path) {
    if (std::none_of(rows.begin(), rows.end(), [&](const auto& row) { return std::string_view(row.path) == path; }))
      append(append, path, Name(path), 0);
  };
#ifdef __OHOS__
  if (!remote) {
    for (const auto& folder : picked_folders_) append_folder(folder);
  } else
#endif
  {
    append(append, "@roots", Tr("磁盘", "Drives"), 0);
  }
  if (pane.loaded && pane.path != "@roots" && pane.path != pane.home) append_folder(pane.path);
  ui::UpdateModelRows(*pane.tree, std::move(rows));
}
bool FileBrowserWindow::TransferReady() const {
  return window_->get_connected() && !window_->get_waiting_for_controller() &&
      panes_[0].loaded && panes_[1].loaded &&
      !panes_[0].busy && !panes_[1].busy && panes_[0].error.empty() && panes_[1].error.empty() &&
      panes_[0].path != "@roots" && panes_[1].path != "@roots" &&
      std::string(window_->get_local_path()) == panes_[0].path &&
      std::string(window_->get_remote_path()) == panes_[1].path;
}
bool FileBrowserWindow::SessionConnected() const {
  // A peer can reconnect with the same ID between UI ticks. Its old window
  // must still close, even if the new connection is already usable.
  return !disconnected_ && transfers_.BrowserConnected(remote_) &&
      connection_generation_ == transfers_.browser().Generation(remote_);
}
void FileBrowserWindow::UpdateAvailability() {
  const bool ready = TransferReady();
  window_->set_transfer_ready(ready);
  window_->set_can_upload(ready && !panes_[0].selected.empty());
  window_->set_can_download(ready && !panes_[1].selected.empty());
  // All selected rows share one immutable list, so selecting a large folder
  // doesn't allocate a copy of the entire selection for every draggable row.
  for (int side = 0; side < 2; ++side)
    drag_selection_[side] = std::make_shared<const std::vector<std::string>>(
        panes_[side].selected.begin(), panes_[side].selected.end());
  // Callback bindings don't track C++ container mutations. Refresh the drag
  // payload only when its selection/directory state changes, never every tick.
  const int revision = window_->get_selection_revision();
  window_->set_selection_revision(revision == INT_MAX ? 0 : revision + 1);
}
void FileBrowserWindow::SelectSource(bool remote) {
  window_->set_source_remote(remote);
  if (!panes_[!remote].selected.empty()) {
    panes_[!remote].selected.clear(); UpdatePane(!remote);
  }
}
slint::DataTransfer FileBrowserWindow::MakeDragData(bool remote, const std::string& path) const {
  slint::DataTransfer result;
  if (!TransferReady()) return result;
  const auto& source = panes_[remote]; const auto& target = panes_[!remote];
  const auto found = std::find_if(source.entries.begin(), source.entries.end(),
      [&](const auto& entry) { return !entry.row.link && std::string(entry.row.path) == path; });
  if (found == source.entries.end()) return result;
  auto payload = std::make_shared<DragPayload>();
  payload->owner = window_owner_; payload->epoch = drag_epoch_; payload->remote = remote;
  payload->source_request = source.request; payload->target_request = target.request;
  payload->source_directory = source.path; payload->target_directory = target.path;
  if (source.selected.count(path)) payload->paths = drag_selection_[remote];
  else payload->paths = std::make_shared<const std::vector<std::string>>(std::initializer_list<std::string>{path});
  // Opaque application data: a remote path must never masquerade as a local
  // file URL when the pointer leaves this window or enters another session.
  result.set_user_data(std::move(payload));
  return result;
}
std::shared_ptr<FileBrowserWindow::DragPayload> FileBrowserWindow::DropPayload(
    bool remote, const slint::DataTransfer& data) const {
  const auto value = data.user_data();
  const auto stored = std::any_cast<std::shared_ptr<DragPayload>>(&value);
  if (!stored || !*stored) return {};
  const auto& payload = *stored;
  if (payload->owner.lock() != window_owner_ || payload->epoch != drag_epoch_ ||
      payload->consumed || payload->remote == remote || !payload->paths || payload->paths->empty() ||
      !TransferReady() || !SessionConnected()) return {};
  const auto& source = panes_[payload->remote]; const auto& target = panes_[remote];
  if (source.request != payload->source_request || target.request != payload->target_request ||
      source.path != payload->source_directory || target.path != payload->target_directory) return {};
  return payload;
}
void FileBrowserWindow::CancelDrag() {
  ++drag_epoch_;
  window_->set_drag_active(false); window_->set_drag_count(0);
  UpdateAvailability();
}
bool FileBrowserWindow::QueueTransfer(bool download, const std::vector<std::string>& paths,
                                      const std::string& destination) {
  if (paths.empty() || !TransferReady() || !SessionConnected()) return false;
  if (!transfers_.Copy(remote_, paths, destination, download)) return false;
  next_sync_ = {};
  window_->set_tasks_expanded(true);
  Notice(Tr("正在准备 ", "Preparing ") + std::to_string(paths.size()) +
         Tr(" 项 → ", paths.size() == 1 ? " item → " : " items → ") + destination, false);
  panes_[download].selected.clear(); UpdatePane(download);
  return true;
}
void FileBrowserWindow::Transfer(bool download) {
  if (!TransferReady()) return;
  auto& source = panes_[download];
  const std::vector<std::string> paths(source.selected.begin(), source.selected.end());
  QueueTransfer(download, paths, panes_[!download].path);
}
void FileBrowserWindow::Notice(const std::string& message, bool error) {
  window_->set_notice(S(message)); window_->set_notice_error(error);
}
std::string FileBrowserWindow::Error(const std::string& code) const {
  if (code == "timeout") return localization::Literal("远端响应超时，请检查连接后重试。", language_);
  if (code == "disconnected") return Tr("连接已断开，请重新连接后打开文件管理器。", "Disconnected. Reconnect and reopen the file manager.");
  if (code == "browser_not_open") return localization::Literal("等待控制端打开文件传输", language_);
  if (code == "directory_unavailable") return Tr("无法打开目录，请检查路径和访问权限后刷新。", "Cannot open folder. Check the path and access permissions, then refresh.");
  if (code == "pagination_unsupported") return Tr("远端版本无法完整读取此目录，请更新远端后重试。", "Update the remote app to load every item in this folder.");
  if (code == "invalid_listing" || code == "listing_expired") return Tr("目录列表未能完整加载，请刷新重试。", "The folder listing could not be fully loaded. Refresh to retry.");
  if (code == "directory_not_writable") return Tr("目标目录不可写，请选择其他目录。", "Cannot write to the destination. Choose another folder.");
  if (code == "incompatible_directory_name") return Tr("Windows 文件夹名不能包含反斜杠，请先重命名再发送。", "Windows folder names cannot contain a backslash. Rename the folder and retry.");
  if (code == "unknown_directory_separator") return Tr("无法识别发送端的目录分隔符，请更新发送端后重试。", "Cannot identify the sender's folder separator. Update the sender and retry.");
  if (code == "symbolic_link") return Tr("所选内容包含符号链接，请选择实际文件或目录。", "Selection contains a symbolic link. Select the original files or folders.");
  if (code == "too_many_files") return Tr("单次最多传输 4096 个文件与目录，请分批选择。", "Select at most 4096 files and folders per transfer.");
  if (code == "file_unreadable") return Tr("文件无法读取，可能已移动或无访问权限。", "Cannot read a file. It may have moved or access was denied.");
  if (code == "busy") return Tr("请求较多，请稍后重试。", "Too many pending requests. Try again shortly.");
  if (code == "already_finished") return Tr("任务已结束，无需取消。", "This transfer has already finished.");
  return Tr("操作失败，请检查所选路径与文件权限后重试。", "Operation failed. Check the paths and file permissions, then retry.");
}
ui::BrowserTask FileBrowserWindow::TaskRow(const FileInfo& task, size_t interrupted) const {
  using Status = FileTransferManager::FileTransferState::FileTransferStatus;
  ui::BrowserTask row{};
  row.id = static_cast<int>(task.file_id); row.name = S(task.file_name); row.receiving = task.receiving;
  row.size = S(Size(task.file_size));
  row.active = task.status == Status::Queued || task.status == Status::Sending || task.status == Status::Receiving || task.status == Status::Cancelling;
  row.queued = task.status == Status::Queued;
  row.failed = task.status == Status::Failed;
  row.can_cancel = !task.batch && (task.status == Status::Queued || task.status == Status::Sending || task.status == Status::Receiving);
  row.progress = task.status == Status::Completed ? 1.f : task.file_size ? std::clamp(float(task.sent_bytes) / task.file_size, 0.f, 1.f) : 0.f;
  if (row.active && !row.queued && !task.batch)
    row.detail = S(Tr("已传输 ", "Transferred ") + Size(task.sent_bytes));
  if (task.Transferring() && !task.verifying) {
    row.speed = S(FormatTransferRate(task.rates.current_bps));
    row.remaining_time = S(FormatTransferRemaining(task.rates.RemainingSeconds(task.RemainingBytes()), language_));
  }
  switch (task.status) {
    case Status::Queued: row.status = S(Tr("待传", "Queued")); break;
    case Status::Sending:
    case Status::Receiving:
      row.status = S(task.verifying ? Tr("校验中", "Verifying")
          : (task.status == Status::Sending ? Tr("发送中 ", "Sending ") : Tr("接收中 ", "Receiving ")) +
              std::to_string(int(row.progress * 100)) + "%");
      break;
    case Status::Completed: row.status = S(Tr("已完成", "Completed")); break;
    case Status::Failed:
      if (task.batch && interrupted) {
        row.failed = false;
        row.status = S(Tr("已中断", "Interrupted"));
      } else if (task.verifying) {
        row.failed = false;
        row.status = S(Tr("校验中", "Verifying"));
      } else if (!task.batch && task.can_restart) {
        row.can_restart = true;
        row.status = S(Tr("需重传", "Interrupted"));
        row.detail = S(Tr("无法从断点继续", "Cannot resume from saved data"));
      } else if (!task.batch && task.resumable) {
        row.failed = false;
        row.can_resume = true;
        row.status = S(Tr("可续传", "Interrupted"));
        row.detail = S(Tr("已传输 ", "Transferred ") + Size(task.sent_bytes) +
                       Tr(" · 最多保留 1 小时", " · Saved up to 1 h"));
      } else {
        row.status = S(task.receiver_at_limit ? localization::failed[language_] : Tr("失败 · 请重试", "Failed · Retry"));
      }
      if (!task.batch && task.resume_limit)
        row.detail = S(Tr("续传缓存已达 10 GiB 上限", "Resume cache limit (10 GiB)"));
      break;
    case Status::Cancelling: row.status = S(Tr("正在取消", "Cancelling")); break;
    case Status::Cancelled: row.status = S(Tr("已取消", "Cancelled")); break;
  }
  if (task.batch) {
    const auto& batch = *task.batch;
    row.expanded = expanded_tasks_.count(task.file_id);
    if (batch.files > 1 && batch.waiting)
      row.waiting = S(FormatQueuedFiles(batch.waiting, language_));
    if (row.queued && !batch.waiting) row.status = S(localization::Literal("正在准备", language_));
    std::string detail;
    if (batch.files) {
      detail = Tr("已完成 ", "Completed ") + std::to_string(batch.completed) + " / " +
          std::to_string(batch.files) + Tr(" 个文件", batch.files == 1 ? " file" : " files");
      if (interrupted) detail += " · " + std::to_string(interrupted) + Tr(" 个已中断", " interrupted");
      if (batch.failed > interrupted)
        detail += " · " + std::to_string(batch.failed - interrupted) + Tr(" 个失败", " failed");
      if (batch.cancelled) detail += " · " + std::to_string(batch.cancelled) + Tr(" 个已取消", " cancelled");
      detail += " · " + Size(task.sent_bytes) + " / " + Size(task.file_size);
    } else {
      row.size = "";
    }
    if (!batch.error.empty() && !(interrupted && batch.error == "disconnected"))
      detail += (detail.empty() ? "" : " · ") + Error(batch.error);
    row.detail = S(detail);
  }
  if (task.receiver_at_limit) {
    const auto& reason = localization::file_receive_limit_reached[language_];
    row.detail = S(task.batch ? reason + " · " + std::string(row.detail) : reason);
  }
  row.child = task.parent_id != 0;
  return row;
}

void FileBrowserWindow::UpdateTasks(std::chrono::steady_clock::time_point now) {
  using Status = FileTransferManager::FileTransferState::FileTransferStatus;
  std::set<uint32_t> live;
  for (auto& task : transfers_.TransferTasks(remote_)) {
    if (task.batch || HasResumeState(task)) live.insert(task.file_id);
    if (HasResumeState(task)) dismissed_.erase(task.parent_id ? task.parent_id : task.file_id);
    if (!task.parent_id && !history_.count(task.file_id)) window_->set_tasks_expanded(true);
    if (task.status == Status::Completed && completed_.insert(task.file_id).second)
      refresh_at_ = now + std::chrono::milliseconds(500);
    history_[task.file_id] = std::move(task);
  }
  // Keep past results, but expired or discarded checkpoints must not leave live buttons.
  std::erase_if(history_, [&](const auto& item) {
    return (item.second.batch || HasResumeState(item.second)) && !live.count(item.first);
  });
  std::map<uint32_t, std::vector<const FileInfo*>> children;
  std::map<uint32_t, size_t> interrupted;
  size_t resumable = 0, verifying = 0, restart = 0, active_verifying = 0;
  // The manager reports interrupted files as failed. Count each file once,
  // including files hidden under a collapsed batch.
  for (const auto& [_, task] : history_) {
    if (task.parent_id) children[task.parent_id].push_back(&task);
    if (!task.batch && task.Transferring() && task.verifying) ++active_verifying;
    if (task.batch || task.status != Status::Failed || !HasResumeState(task)) continue;
    if (task.parent_id) ++interrupted[task.parent_id];
    if (task.verifying) ++verifying;
    else if (task.can_restart) ++restart;
    else ++resumable;
  }

  FileTransferManager::FileTransferState::FileCounts totals;
  bool preparing = false;
  std::vector<ui::BrowserTask> rows;
  for (auto it = history_.rbegin(); it != history_.rend(); ++it) {
    const auto& [id, task] = *it;
    if (task.parent_id || dismissed_.count(id)) continue;
    auto row = TaskRow(task, task.batch ? interrupted[id] : 0);
    row.group = children.contains(id);
    task.CountFiles(totals);
    preparing |= task.batch && !task.batch->queued;
    rows.push_back(std::move(row));
    if (expanded_tasks_.count(id)) {
      for (const auto* child : children[id]) rows.push_back(TaskRow(*child));
    }
  }
  totals.failed -= std::min(totals.failed, resumable + verifying + restart);
  totals.transferring -= std::min(totals.transferring, active_verifying);
  verifying += active_verifying;
  std::string summary;
  const auto append = [&](const std::string& text) {
    if (!summary.empty()) summary += " · ";
    summary += text;
  };
  if (totals.files) append(std::to_string(totals.files) + Tr(" 个文件", totals.files == 1 ? " file" : " files"));
  if (totals.transferring) append(std::to_string(totals.transferring) + Tr(" 个传输中", " active"));
  if (totals.waiting) append(FormatQueuedFiles(totals.waiting, language_));
  if (resumable) append(std::to_string(resumable) + Tr(" 个可续传", " resumable"));
  if (restart) append(std::to_string(restart) + Tr(" 个需重传", restart == 1 ? " needs restart" : " need restart"));
  if (verifying) append(std::to_string(verifying) + Tr(" 个校验中", " verifying"));
  if (preparing) append(localization::Literal("正在准备", language_));
  if (totals.cancelling) append(std::to_string(totals.cancelling) + Tr(" 个正在取消", " cancelling"));
  if (totals.completed) append(std::to_string(totals.completed) + Tr(" 个已完成", " completed"));
  if (totals.failed) append(std::to_string(totals.failed) + Tr(" 个失败", " failed"));
  if (totals.cancelled) append(std::to_string(totals.cancelled) + Tr(" 个已取消", " cancelled"));
  if (summary.empty() && !rows.empty()) summary = Tr("已完成", "Completed");
  window_->set_task_summary(S(summary));
  ui::UpdateModelRows(*tasks_, std::move(rows));
}

bool FileBrowserWindow::Tick() {
  // Connection lifetime is checked every UI tick, outside the throttled
  // directory/progress refresh. All native window operations stay on this thread.
  if (!SessionConnected()) {
    disconnected_ = true;
    show_pending_ = false;
    window_->set_connected(false);
    CancelDrag();
    requests_.clear();
    window_->hide();
    return false;
  }
  ShowWhenReady();
  const auto now = std::chrono::steady_clock::now();
  if (now < next_sync_) return true;
  next_sync_ = now + std::chrono::milliseconds(150);
  auto& window = window_->window();
  if (Visible() && !window.is_fullscreen() && !window.is_maximized()) {
    if (const auto area = fit_.Changed(window))
      fit_.Fit(window_, *area, window_work_area::CurrentSize(window));
  }
  for (auto& event : transfers_.browser().TakeEvents(remote_)) {
    if (!event.id) {
      const bool ok = event.result.value("ok", false);
      if (!ok || !window_->get_notice_error())
        Notice(ok ? event.result.value("message", "") == "cancelling"
                    ? Tr("正在取消传输…", "Cancelling transfer…")
                    : Tr("已加入队列，文件将依次传输", "Added to the queue. Files transfer one at a time.")
                  : Error(event.result.value("error", "unknown")), !ok);
      if (ok) refresh_at_ = now + std::chrono::seconds(1);
      continue;
    }
    const auto found = requests_.find(event.id);
    if (found == requests_.end()) continue;
    const auto request = found->second;
    auto& pane = panes_[request.remote];
    if (!request.tree && pane.request != event.id) continue;
    if (event.result.value("loading", false)) {
      if (!request.tree) {
        pane.loading = Tr("正在加载 ", "Loading ") + std::to_string(event.result.value("loaded", size_t{})) +
            " / " + std::to_string(event.result.value("total", size_t{})) + Tr(" 项…", " items…");
        if (request.remote) window_->set_remote_status(S(pane.loading));
        else window_->set_local_status(S(pane.loading));
      }
      continue;
    }
    requests_.erase(found);
    if (!request.tree) pane.busy = false;
    const bool ok = event.result.value("ok", false);
    const auto error = ok ? std::string{} : event.result.value("error", "unknown");
    if (request.remote && !request.tree) {
      window_->set_waiting_for_controller(!controller_ && error == "browser_not_open");
      window_->set_remote_timeout(error == "timeout");
      if (error == "timeout") window_->set_retry_path(S(request.path));
    }
    if (!ok) {
      pane.error = request.remote && !request.tree && window_->get_waiting_for_controller()
          ? std::string{} : Error(error);
      if (request.tree) pane.expanded.erase(request.path);
    } else {
      try {
        const auto path = event.result.at("path").get<std::string>();
        const auto& entries = event.result.at("entries");
        if (!entries.is_array()) throw std::runtime_error("invalid");
        std::vector<ui::BrowserEntry> rows;
        rows.reserve(entries.size());
        std::vector<Entry> sortable;
        if (!request.tree) sortable.reserve(entries.size());
        for (const auto& entry : entries) {
          ui::BrowserEntry row{};
          const auto name = entry.at("name").get<std::string>();
          if (name.empty() || name == "." || name == "..") continue;
          // Paths from a different operating system are opaque to this UI.
          row.name = S(name); row.path = S(path == "@roots" ? entry.at("path").get<std::string>() : Join(path, name));
          row.directory = entry.at("directory").get<bool>(); row.link = entry.value("link", false);
          const auto bytes = entry.at("size").get<uint64_t>();
          const auto timestamp = entry.at("modified").get<std::string>();
          row.size = S(Size(bytes));
          auto modified = timestamp.substr(0, 10);
          std::replace(modified.begin(), modified.end(), '-', '/');
          row.modified = S(modified);
          if (!request.tree) {
            Entry item{row, name, timestamp, bytes, std::nullopt};
            std::transform(item.name_key.begin(), item.name_key.end(), item.name_key.begin(),
                [](unsigned char c) { return std::tolower(c); });
            if (entry.contains("modified_ms") && entry["modified_ms"].is_number_integer())
              item.modified_ms = entry["modified_ms"].get<int64_t>();
            sortable.push_back(std::move(item));
          }
          rows.push_back(std::move(row));
        }
        pane.directories[path] = rows;
        if (!request.tree) {
          // A name filter belongs to the open folder. Preserve it on refresh,
          // but don't silently hide entries after navigating somewhere else.
          if (pane.path != path) pane.filter.clear();
          pane.path = path; pane.parent = event.result.at("parent").get<std::string>();
          if (request.path.empty()) pane.home = path;
#ifdef __OHOS__
          if (!request.remote) {
            // Keep the canonical path only after the selected folder was readable.
            if (request.picked_folder) picked_folders_.insert(path);
            if (path == pane.home || picked_folders_.count(path)) pane.parent.clear();
          }
#endif
          pane.entries = std::move(sortable); pane.error.clear(); pane.loaded = true;
          SortEntries(pane);
          pane.expanded.insert(path);
        }
      } catch (...) { pane.error = Error("unknown"); }
    }
    if (!request.tree) {
      if (request.remote) window_->set_remote_path(S(pane.path)); else window_->set_local_path(S(pane.path));
    }
    UpdatePane(request.remote); UpdateTree(request.remote);
  }
  // Keep the local selection intact. Consume the notification only after
  // the outstanding list reply, even if the two arrive out of order.
  if (window_->get_waiting_for_controller() && !panes_[1].busy &&
      transfers_.TakeBrowserReady(remote_, connection_generation_))
    Navigate(true, panes_[1].path);
  UpdateTasks(now);
  if (!window_->get_drag_active() && refresh_at_ != std::chrono::steady_clock::time_point{} && now >= refresh_at_) {
    refresh_at_ = {};
    for (int side = 0; side < 2; ++side)
      if (panes_[side].loaded && !panes_[side].busy && panes_[side].selected.empty() &&
          std::string(side ? window_->get_remote_path() : window_->get_local_path()) == panes_[side].path)
        Navigate(side, panes_[side].path);
  }
  const bool ready = TransferReady();
  if (window_->get_transfer_ready() != ready) UpdateAvailability();
  return true;
}

}  // namespace crossdesk
