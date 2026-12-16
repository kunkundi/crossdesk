/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-07
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _REMOTE_CURSOR_BITMAP_H_
#define _REMOTE_CURSOR_BITMAP_H_

#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <utility>
#include <vector>

namespace crossdesk {

struct CursorImage;

struct CapturedCursorImage {
  uint32_t width = 0;
  uint32_t height = 0;
  int32_t hotspot_x = 0;
  int32_t hotspot_y = 0;
  float scale_factor = 1.0f;
  std::vector<uint8_t> rgba;  // Top-down, straight RGBA8888.
  // Optional monochrome AND plane followed by XOR, both top-down, MSB
  // first, with each row rounded up to a byte. RGBA is always the fallback.
  std::vector<uint8_t> and_xor_mask{};

  std::size_t MaskStride() const { return (width + 7) / 8; }
  std::size_t MaskSize() const { return MaskStride() * height * 2; }
};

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

std::shared_ptr<const CapturedCursorImage> DecodeCursorImage(const CursorImage& image);

}  // namespace crossdesk

#endif
