/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-13
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PREVIEW_BANDWIDTH_H_
#define _PREVIEW_BANDWIDTH_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <minirtc.h>

namespace crossdesk::gallery {
struct PreviewBandwidthDemand {
  int width = 0;
  int height = 0;
  int fps = 0;  // Zero excludes this stream from the shared budget.
  MiniRtcVideoQuality quality = MiniRtcVideoQualityLow;
  bool foreground = false;

  bool operator==(const PreviewBandwidthDemand& other) const {
    return width == other.width && height == other.height && fps == other.fps &&
           quality == other.quality && foreground == other.foreground;
  }

  int Estimate() const {
    if (fps <= 0) return 0;
    const bool sized = width > 0 && height > 0;
    const auto rates = MiniRtcEstimateVideoBitrate(
        MiniRtcVideoContentTypeScreenContent, quality,
        sized ? width : 0, sized ? height : 0, fps);
    // DeskHub shares a transport budget. Reserve 25% over the payload ceiling
    // for RTP and repair, rounded up to the next 50 kbps.
    const int demand = (rates.maximum_bps * 5 / 4 + 49'999) / 50'000 * 50'000;
    return std::clamp(demand, 150'000, 100'000'000);
  }
};

inline std::vector<int> AllocatePreviewBandwidth(
    const std::vector<PreviewBandwidthDemand>& demands, int budget_bps) {
  std::vector<int> desired(demands.size(), 0);
  if (budget_bps <= 0) return desired;
  int active = 0;
  int64_t desired_total = 0;
  for (std::size_t i = 0; i < demands.size(); ++i) {
    desired[i] = demands[i].Estimate();
    active += desired[i] > 0;
    desired_total += desired[i];
  }
  if (desired_total <= budget_bps) return desired;

  int remaining = budget_bps;
  std::vector<int> result(demands.size(), 0);
  // First preserve a small fair share for every visible device, then perform
  // weighted max-min allocation. Satisfied devices return unused capacity.
  const int baseline = std::min(100'000, remaining / active);
  for (std::size_t i = 0; i < demands.size(); ++i) {
    result[i] = std::min(desired[i], baseline);
    remaining -= result[i];
  }
  while (remaining > 0) {
    int weights = 0;
    for (std::size_t i = 0; i < demands.size(); ++i)
      if (result[i] < desired[i])
        weights += demands[i].foreground ? 4 : 1;
    if (!weights) break;
    const int available = remaining;
    for (std::size_t i = 0; i < demands.size() && remaining > 0; ++i) {
      if (result[i] >= desired[i]) continue;
      const int share = int(int64_t(available) *
                            (demands[i].foreground ? 4 : 1) / weights);
      const int extra = std::min({remaining, desired[i] - result[i],
                                  std::max(1, share)});
      result[i] += extra;
      remaining -= extra;
    }
  }
  return result;
}

// Compare inputs before querying MiniRTC so an unchanged UI refresh skips
// both bitrate estimation and allocation.
class PreviewBandwidthAllocator {
 public:
  const std::vector<int>& Allocate(
      const std::vector<PreviewBandwidthDemand>& demands, int budget_bps) {
    if (budget_bps_ != budget_bps || demands_ != demands) {
      demands_ = demands;
      budget_bps_ = budget_bps;
      allocations_ = AllocatePreviewBandwidth(demands, budget_bps);
    }
    return allocations_;
  }

 private:
  int budget_bps_ = -1;
  std::vector<PreviewBandwidthDemand> demands_;
  std::vector<int> allocations_;
};
}  // namespace crossdesk::gallery

#endif
