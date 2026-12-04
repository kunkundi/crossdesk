/*
 * @Author: DI JUNKUN
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CLIPBOARD_TEXT_SYNC_STATE_H_
#define _CLIPBOARD_TEXT_SYNC_STATE_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace crossdesk {

// Pure state machine for local/remote text clipboard synchronization.
// Tracks per-copy monotonic IDs so multiple remote sessions can independently
// receive shareable copies on focus switch without echoing back to the origin
// peer or leaking pre-existing / non-shareable clipboard entries.
class ClipboardTextSyncState {
 public:
  struct ObserveResult {
    bool changed = false;
    bool should_broadcast = false;
    uint64_t copy_id = 0;
  };

  // Reset baseline on Initialize() or global SetSyncEnabled(true/false).
  // Keeps next_copy_id_ monotonic so previously recorded per-session copy IDs
  // can never collide with new copies after a reset.
  void Reset(uint64_t initial_change) {
    current_ = {};
    if (initial_change != 0) {
      baseline_change_ = initial_change;
      last_observed_change_ = initial_change;
      has_zero_change_baseline_ = true;
    } else {
      baseline_change_.reset();
      last_observed_change_.reset();
      has_zero_change_baseline_ = false;
    }
  }

  // On backends without a sequence counter (change == 0), record that an
  // external clipboard update already occurred after initialization so the
  // subsequent text read is not swallowed as the startup baseline.
  void MarkZeroChangeExternalCopy() {
    if (!baseline_change_.has_value()) {
      has_zero_change_baseline_ = true;
    }
  }

  bool IsUnchanged(uint64_t change) const {
    return change != 0 && last_observed_change_.has_value() &&
           *last_observed_change_ == change;
  }

  // Whether an observed sample at |change| represents the initial baseline
  // (e.g., startup or global re-enable) that should not be published.
  bool IsBaseline(uint64_t change) const {
    if (change != 0) {
      return baseline_change_.has_value() && *baseline_change_ == change;
    }
    return !has_zero_change_baseline_;
  }

  // Record a programmatic write to the local OS clipboard (from a remote peer
  // or a local helper such as Copy Password).
  // |change| must be sampled immediately after writing to the OS clipboard.
  // Returns the assigned monotonic copy ID (always >= 1).
  uint64_t RecordWrite(uint64_t change, std::string text,
                       std::string origin_peer, bool shareable) {
    if (change != 0) {
      last_observed_change_ = change;
      if (baseline_change_.has_value() && *baseline_change_ == change) {
        baseline_change_.reset();
      }
    }
    has_zero_change_baseline_ = true;
    current_.id = ++next_copy_id_;
    current_.text = std::move(text);
    current_.origin_peer = std::move(origin_peer);
    current_.shareable = shareable && !current_.text.empty();
    return current_.id;
  }

  // Record that the OS clipboard now holds non-text content (files, image, or
  // empty). Returns true if a non-empty text entry was cleared.
  bool ObserveNonText(uint64_t change) {
    const bool had_text = !current_.text.empty();
    if (change != 0) {
      last_observed_change_ = change;
    }
    has_zero_change_baseline_ = true;
    current_ = {};
    return had_text;
  }

  // Observe local OS clipboard text.
  // |change| is Clipboard::ChangeCount() (0 on backends without a counter).
  // |external_change| should be true ONLY when the platform reliably reports
  // that an external process changed the clipboard (not our own write).
  ObserveResult ObserveText(uint64_t change, std::string text,
                            bool external_change, size_t max_bytes) {
    ObserveResult result;

    if (change != 0) {
      if (last_observed_change_.has_value() && *last_observed_change_ == change) {
        return result;
      }
      const bool baseline =
          baseline_change_.has_value() && *baseline_change_ == change;
      last_observed_change_ = change;
      has_zero_change_baseline_ = true;
      if (baseline) {
        current_ = {};
        if (text.size() <= max_bytes) {
          current_.text = std::move(text);
        }
        return result;
      }
      result.changed = true;
      current_.id = ++next_copy_id_;
      current_.origin_peer.clear();
      const bool oversized = text.size() > max_bytes;
      current_.shareable = !text.empty() && !oversized;
      // Avoid retaining oversized payloads in memory when a change counter can
      // already suppress re-observation of the same clipboard snapshot.
      current_.text = oversized ? std::string{} : std::move(text);
      result.should_broadcast = current_.shareable;
      result.copy_id = current_.id;
      return result;
    }

    // Backends without a sequence counter (Linux / HarmonyOS).
    if (!has_zero_change_baseline_) {
      has_zero_change_baseline_ = true;
      current_ = {};
      current_.text = std::move(text);
      return result;
    }

    if (text == current_.text && !external_change) {
      return result;
    }

    result.changed = true;
    current_.id = ++next_copy_id_;
    current_.text = std::move(text);
    current_.origin_peer.clear();
    current_.shareable =
        !current_.text.empty() && current_.text.size() <= max_bytes;
    result.should_broadcast = current_.shareable;
    result.copy_id = current_.id;
    return result;
  }

  bool HasShareableText() const {
    return current_.shareable && current_.id != 0 && !current_.text.empty();
  }

  bool ShouldSyncToViewer(const std::string& remote_id,
                          uint64_t viewer_synced_copy_id) const {
    if (!HasShareableText()) return false;
    if (!current_.origin_peer.empty() && current_.origin_peer == remote_id) {
      return false;
    }
    return viewer_synced_copy_id != current_.id;
  }

  uint64_t current_copy_id() const { return current_.id; }
  const std::string& current_text() const { return current_.text; }
  const std::string& origin_peer() const { return current_.origin_peer; }
  std::optional<uint64_t> last_observed_change() const {
    return last_observed_change_;
  }

 private:
  struct CopyEntry {
    uint64_t id = 0;
    std::string text;
    std::string origin_peer;
    bool shareable = false;
  };

  uint64_t next_copy_id_ = 0;
  std::optional<uint64_t> baseline_change_;
  std::optional<uint64_t> last_observed_change_;
  bool has_zero_change_baseline_ = false;
  CopyEntry current_;
};

}  // namespace crossdesk

#endif  // _CLIPBOARD_TEXT_SYNC_STATE_H_
