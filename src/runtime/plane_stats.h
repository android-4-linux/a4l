// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (GL plane present). No GPL-3.0 sources.
//
// ACL_FRAME_STATS for a SurfaceView's GL on the plane: what the app's render
// thread does between two swaps, and how many of its frames reach the
// compositor. The view tree's own numbers (jank-stats) do not cover it.
//
// An engine such as a map draws only while something moves. A gap longer than
// kPauseNs is a pause and is counted, not timed: in the average it would hide
// the rate of the frames that were drawn one after another.
#ifndef ACL_RUNTIME_PLANE_STATS_H
#define ACL_RUNTIME_PLANE_STATS_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace acl::runtime {

class PlaneStats {
 public:
  static constexpr std::size_t kFrames = 120;
  static constexpr std::uint64_t kPauseNs = 250'000'000;

  struct Report {
    double fps = 0;  // over the timed intervals, pauses left out
    double p50_ms = 0, p99_ms = 0, max_ms = 0;  // swap to swap
    std::uint32_t late = 0;    // intervals over 1.5 refresh periods
    double app_ms = 0;         // the app between two swaps, average
    double swap_ms = 0;        // inside the driver's swap, average
    double wait_ms = 0;        // held to the refresh rate, average
    std::uint32_t pauses = 0;  // gaps longer than kPauseNs
    std::uint32_t swaps = 0;   // frames the app swapped, all of them
    std::int64_t shown = -1;   // of those, committed; -1: not known
  };

  // One swap: entered at `begin`, the driver done at `swapped`, back to the
  // app at `returned` (monotonic ns). `shown_total` is the presenter's count
  // of frames committed so far, negative if it has none. A report every
  // kFrames timed intervals.
  std::optional<Report> add(std::uint64_t begin,
                            std::uint64_t swapped,
                            std::uint64_t returned,
                            std::int64_t shown_total,
                            std::uint64_t refresh_ns) noexcept {
    if (last_begin_ == 0) {
      shown_base_ = shown_total;
    } else {
      ++swaps_;
      const std::uint64_t gap = since(last_begin_, begin);
      if (gap > kPauseNs) {
        ++pauses_;
      } else {
        const std::uint64_t refresh = refresh_ns > 0 ? refresh_ns : 16'666'667;
        if (gap > refresh + refresh / 2)
          ++late_;
        gap_[n_++] = gap;
        gap_sum_ += gap;
        app_sum_ += since(last_returned_, begin);
        swap_sum_ += last_swap_ns_;
        wait_sum_ += last_wait_ns_;
      }
    }
    last_begin_ = begin;
    last_returned_ = returned;
    last_swap_ns_ = since(begin, swapped);
    last_wait_ns_ = since(swapped, returned);
    if (n_ < kFrames)
      return std::nullopt;

    std::sort(gap_.begin(), gap_.end());
    Report r;
    r.fps = gap_sum_ > 0 ? 1e9 * kFrames / static_cast<double>(gap_sum_) : 0;
    r.p50_ms = ms(gap_[kFrames / 2]);
    r.p99_ms = ms(gap_[kFrames * 99 / 100]);
    r.max_ms = ms(gap_.back());
    r.late = late_;
    r.app_ms = ms(app_sum_) / kFrames;
    r.swap_ms = ms(swap_sum_) / kFrames;
    r.wait_ms = ms(wait_sum_) / kFrames;
    r.pauses = pauses_;
    r.swaps = swaps_;
    if (shown_total >= 0 && shown_base_ >= 0 && shown_total >= shown_base_)
      r.shown = shown_total - shown_base_;
    shown_base_ = shown_total;
    clear_window();
    return r;
  }

  // Another window is on the plane: its first frame starts a new series.
  void restart() noexcept {
    last_begin_ = 0;
    clear_window();
  }

 private:
  static constexpr std::uint64_t since(std::uint64_t from,
                                       std::uint64_t to) noexcept {
    return to > from ? to - from : 0;
  }
  static constexpr double ms(std::uint64_t ns) noexcept {
    return static_cast<double>(ns) / 1e6;
  }
  void clear_window() noexcept {
    n_ = 0;
    gap_sum_ = app_sum_ = swap_sum_ = wait_sum_ = 0;
    late_ = pauses_ = swaps_ = 0;
  }

  std::array<std::uint64_t, kFrames> gap_{};
  std::size_t n_ = 0;
  std::uint64_t last_begin_ = 0, last_returned_ = 0;
  std::uint64_t last_swap_ns_ = 0, last_wait_ns_ = 0;
  std::uint64_t gap_sum_ = 0, app_sum_ = 0, swap_sum_ = 0, wait_sum_ = 0;
  std::uint32_t late_ = 0, pauses_ = 0, swaps_ = 0;
  std::int64_t shown_base_ = -1;
};

}  // namespace acl::runtime

#endif  // ACL_RUNTIME_PLANE_STATS_H
