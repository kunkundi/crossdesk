#ifndef CROSSDESK_GUI_CURSOR_IMAGE_H_
#define CROSSDESK_GUI_CURSOR_IMAGE_H_

#include <list>
#include <memory>
#include <string>
#include <utility>

#include <remote_action.h>

#include "captured_cursor_image.h"

namespace crossdesk {

// Cache admission order follows cursor-image messages so both peers evict the
// same entry without coupling bitmap delivery to cursor-state timing.
template <typename Value>
class CursorImageCache {
 public:
  const Value* Find(uint64_t id) const {
    for (const auto& entry : entries_)
      if (entry.first == id) return &entry.second;
    return nullptr;
  }

  bool Touch(uint64_t id) {
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
      if (it->first != id) continue;
      entries_.splice(entries_.begin(), entries_, it);
      return true;
    }
    return false;
  }

  void Insert(uint64_t id, Value value) {
    if (Touch(id)) {
      entries_.front().second = std::move(value);
      return;
    }
    entries_.emplace_front(id, std::move(value));
    if (entries_.size() > 64) entries_.pop_back();
  }

  void Clear() { entries_.clear(); }

 private:
  std::list<std::pair<uint64_t, Value>> entries_;
};

uint64_t CursorImageId(const CapturedCursorImage& image);
std::string EncodeCursorImage(const CapturedCursorImage& image, uint64_t id);
std::shared_ptr<const CapturedCursorImage> DecodeCursorImage(const CursorImage& image);

}  // namespace crossdesk

#endif
