/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-28
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _TRANSFER_RATE_H_
#define _TRANSFER_RATE_H_

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace crossdesk {

struct TransferRates {
  double current_bps = 0;
  double eta_bps = 0;
  bool stalled = false;

  double RemainingSeconds(uint64_t bytes) const {
    return eta_bps > 0 ? bytes * 8.0 / eta_bps : 0;
  }
};

// Track acknowledged or received bytes. Only the speed label uses the latest
// interval. ETA uses cumulative bytes and elapsed time since the last rate change.
class TransferRateSampler {
 public:
  using Clock = std::chrono::steady_clock;

  explicit TransferRateSampler(Clock::time_point now, uint64_t bytes = 0,
                               TransferRates initial = {})
      : updated_(now), last_progress_(now), bytes_(bytes), rates_(initial) {}

  bool Due(Clock::time_point now) const {
    return now - updated_ >= std::chrono::seconds(1);
  }

  TransferRates Update(Clock::time_point now, uint64_t transferred) {
    if (transferred < bytes_) {
      *this = TransferRateSampler(now, transferred);
      return rates_;
    }
    if (!Due(now)) return rates_;
    const Interval sample{(transferred - bytes_) * 8.0,
                          std::chrono::duration<double>(now - updated_).count()};
    updated_ = now;
    bytes_ = transferred;
    rates_.current_bps = sample.Rate();
    if (sample.bits > 0) {
      last_progress_ = now;
      rates_.stalled = false;
    } else if (now - last_progress_ >= std::chrono::seconds(3)) {
      count_ = 0;
      cumulative_ = {};
      rates_.eta_bps = 0;
      rates_.stalled = transferred > 0;
      return rates_;
    } else if (!count_) {
      return rates_;
    }

    if (count_ == history_.size()) {
      std::move(history_.begin() + 1, history_.end(), history_.begin());
      --count_;
    }
    history_[count_++] = sample;
    cumulative_ += sample;
    // Wait for two measurements and hold the estimate across a brief gap.
    // The gap still counts towards elapsed time when data resumes.
    if (count_ < 2 || sample.bits == 0) return rates_;
    if (count_ == history_.size()) RebaseIfNeeded();
    rates_.eta_bps = cumulative_.Rate();
    return rates_;
  }

 private:
  struct Interval {
    double bits = 0, seconds = 0;
    double Rate() const { return bits / seconds; }
    Interval& operator+=(Interval other) {
      bits += other.bits;
      seconds += other.seconds;
      return *this;
    }
  };

  void RebaseIfNeeded() {
    // React quickly to a step change only if all three new samples are
    // clearly outside the previous range. A single burst is not a new rate.
    const auto by_rate = [](const Interval& a, const Interval& b) { return a.Rate() < b.Rate(); };
    const auto mid = history_.begin() + 3;
    const auto [low, high] = std::minmax_element(history_.begin(), mid, by_rate);
    const auto [recent_low, recent_high] = std::minmax_element(mid, history_.end(), by_rate);
    if (recent_low->Rate() > high->Rate() * 1.25 ||
        (recent_low->bits > 0 && recent_high->Rate() < low->Rate() * 0.75)) {
      std::move(mid, history_.end(), history_.begin());
      count_ = 3;
    } else {
      // Catch gradual changes on long transfers. Pair samples so delayed
      // acknowledgements can catch up before comparing with the long-term mean.
      if (cumulative_.seconds < 12) return;
      const double mean = cumulative_.Rate();
      bool faster = true, slower = true;
      for (std::size_t i = 0; i < count_; i += 2) {
        Interval pair = history_[i];
        pair += history_[i + 1];
        faster = faster && pair.Rate() > mean * 1.15;
        slower = slower && pair.bits > 0 && pair.Rate() < mean * 0.85;
      }
      if (!faster && !slower) return;
    }
    cumulative_ = {};
    for (std::size_t i = 0; i < count_; ++i) cumulative_ += history_[i];
  }

  Clock::time_point updated_, last_progress_;
  uint64_t bytes_;
  TransferRates rates_;
  Interval cumulative_;
  std::array<Interval, 6> history_{};
  std::size_t count_ = 0;
};

}  // namespace crossdesk

#endif
