/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-28
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _REMOTE_DISPLAY_CATALOG_H_
#define _REMOTE_DISPLAY_CATALOG_H_

#include <display_stream_id.h>
#include <remote_action.h>

#include <mutex>
#include <string_view>

namespace crossdesk {

// One catalog per control connection. A capability-only hello never replaces a
// published view. Stream names and binding lifetimes are connection-local.
class RemoteDisplayCatalog {
 public:
  struct Selection {
    int current = 0;
    int pending = -1;
  };

  void Reset() {
    std::lock_guard lock(mutex_);
    slots_.clear();
    revision_ = epoch_ = next_ = 0;
    active_ = pending_slot_ = -1;
    ready_ = false;
  }

  bool Update(const RemoteAction& action) {
    std::lock_guard lock(mutex_);
    if (!action.display_revision) return revision_ == 0;
    if (action.display_revision < revision_ || action.view_epoch < epoch_) return false;
    if (action.view_epoch != epoch_ || active_ != action.active_display.value_or(-1)) ready_ = false;
    slots_ = action.display_bindings;
    active_ = action.active_display.value_or(-1);
    revision_ = action.display_revision;
    epoch_ = action.view_epoch;
    if (action.selection_request == next_) pending_slot_ = -1;
    return true;
  }

  bool Live() const {
    std::lock_guard lock(mutex_);
    return revision_ != 0;
  }

  int Active(int legacy) const {
    std::lock_guard lock(mutex_);
    return revision_ ? active_ : legacy;
  }

  Selection SelectionOr(Selection legacy) const {
    std::lock_guard lock(mutex_);
    return revision_ ? Selection{active_, pending_slot_} : legacy;
  }

  uint64_t Revision() const {
    std::lock_guard lock(mutex_);
    return revision_;
  }

  void CancelSelection(uint64_t request) {
    if (!request) return;
    std::lock_guard lock(mutex_);
    if (request == next_) pending_slot_ = -1;
  }

  std::string Stream(int slot) const {
    std::lock_guard lock(mutex_);
    if (slot < 0) return {};
    if (!revision_) return MakeDisplayStreamId(slot);
    return Valid(slot) ? slots_[slot].stream_id : std::string{};
  }

  int Slot(std::string_view stream) const {
    std::lock_guard lock(mutex_);
    for (size_t i = 0; i < slots_.size(); ++i)
      if (slots_[i].binding && stream == slots_[i].stream_id) return static_cast<int>(i);
    return -1;
  }

  bool AcceptFrame(std::string_view stream) {
    std::lock_guard lock(mutex_);
    if (!revision_) return true;
    if (!Valid(active_) || slots_[active_].stream_id != stream) return false;
    ready_ = true;
    return true;
  }

  // Platforms with render completion callbacks can defer input until the
  // first frame is actually submitted to the current view.
  void Presented(int slot, uint64_t epoch) {
    std::lock_guard lock(mutex_);
    if (epoch == epoch_ && slot == active_ && Valid(slot)) ready_ = true;
  }

  // Stamp at the point where the application chooses its input target.
  bool Stamp(RemoteAction& action);
  // Synchronous senders resolve failure here. Async bridges carry the
  // stamped request number to their completion handler instead.
  template <typename Sender>
  bool Send(RemoteAction action, Sender send) {
    if (!Stamp(action)) return false;
    const auto bytes = action.to_json();
    if (!bytes.empty() && send(bytes)) return true;
    CancelSelection(action.selection_request);
    return false;
  }

 private:
  bool Valid(int slot) const {
    return slot >= 0 && static_cast<size_t>(slot) < slots_.size() && slots_[slot].binding;
  }
  mutable std::mutex mutex_;
  std::vector<RemoteDisplayBinding> slots_;
  uint64_t revision_ = 0, epoch_ = 0, next_ = 0;
  int active_ = -1, pending_slot_ = -1;
  bool ready_ = false;
};

}  // namespace crossdesk

#endif
