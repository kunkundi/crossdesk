#ifndef CROSSDESK_DXGI_CURSOR_STATE_H_
#define CROSSDESK_DXGI_CURSOR_STATE_H_

#include <cstdint>
#include <mutex>

namespace crossdesk {

// Cursor suppression applies to the entire desktop. Pointer-plane metadata
// belongs to each output duplication and is tracked by its capture thread.
class DxgiCursorState {
 public:
  void SetPrivacyCursorHidden(bool hidden) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (privacy_cursor_hidden_ == hidden) return;
    const bool previous = HiddenLocked();
    privacy_cursor_hidden_ = hidden;
    RefreshHiddenState(previous);
  }

  void SetExternalCursorHidden(bool hidden) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (external_cursor_hidden_ == hidden) return;
    const bool previous = HiddenLocked();
    external_cursor_hidden_ = hidden;
    RefreshHiddenState(previous);
  }

  bool LocalPrivacyCursorHidden() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return privacy_cursor_hidden_;
  }

  bool ExternalCursorHidden() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return external_cursor_hidden_;
  }

  void SetExternalControllerAvailable(bool available) {
    std::lock_guard<std::mutex> lock(mutex_);
    external_controller_available_ = available;
  }
  bool ExternalControllerAvailable() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return external_controller_available_;
  }

  uint64_t CursorVisibilityRevision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return visibility_revision_;
  }

 private:
  bool HiddenLocked() const { return privacy_cursor_hidden_ || external_cursor_hidden_; }
  void RefreshHiddenState(bool previous) {
    if (previous == HiddenLocked()) return;
    ++visibility_revision_;
  }

 public:
  bool PrivacyCursorHidden() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return HiddenLocked();
  }

 private:
  mutable std::mutex mutex_;
  bool privacy_cursor_hidden_ = false;
  bool external_cursor_hidden_ = false;
  bool external_controller_available_ = false;
  uint64_t visibility_revision_ = 0;
};

inline DxgiCursorState& SharedDxgiCursorState() {
  static DxgiCursorState state;
  return state;
}

}  // namespace crossdesk

#endif  // CROSSDESK_DXGI_CURSOR_STATE_H_
