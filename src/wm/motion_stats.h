// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (view tree present). No GPL-3.0 sources.
//
// ACL_FRAME_STATS for what moves on the screen. An app places a scroll or an
// animation by the time its frame is given (Choreographer.frameTimeNanos), and
// the frame is seen when the compositor shows it. Motion is even where the
// steps between the two kinds of time are the same. Frames that are all in
// time, with uneven frame times, stutter as well.
//
// A gap longer than kPauseNs is a pause, or the idle redraw, and is left out.
#ifndef ACL_WM_MOTION_STATS_H
#define ACL_WM_MOTION_STATS_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace acl::wm {

class MotionStats {
 public:
  static constexpr std::size_t kSteps = 120;
  static constexpr std::uint64_t kPauseNs = 100'000'000;

  struct Report {
    double fps = 0;  // shown, pauses left out
    // Steps shown after one refresh, two, and more.
    std::uint32_t one = 0, two = 0, more = 0;
    std::uint32_t still = 0;   // given the frame time of the one before
    std::uint32_t uneven = 0;  // off by half a refresh or more
    double off_p50_ms = 0, off_p90_ms = 0;  // how far a step is off
    double lag_ms = 0;  // from the frame's time to the screen, average
  };

  // A frame that was drawn for `content_ns` was shown at `shown_ns`.
  std::optional<Report> add(std::uint64_t content_ns,
                            std::uint64_t shown_ns,
                            std::uint64_t refresh_ns) noexcept {
    const std::uint64_t was_content = content_, was_shown = shown_;
    content_ = content_ns;
    shown_ = shown_ns;
    if (was_shown == 0 || shown_ns <= was_shown || content_ns < was_content ||
        shown_ns - was_shown > kPauseNs)
      return std::nullopt;
    const std::uint64_t refresh = refresh_ns > 0 ? refresh_ns : 16'666'667;
    const std::uint64_t shown = shown_ns - was_shown;
    const std::uint64_t moved = content_ns - was_content;
    const std::uint64_t off = shown > moved ? shown - moved : moved - shown;
    const std::uint64_t refreshes = (shown + refresh / 2) / refresh;
    ++(refreshes <= 1 ? r_.one : refreshes == 2 ? r_.two : r_.more);
    if (moved == 0)
      ++r_.still;
    if (off >= refresh / 2)
      ++r_.uneven;
    off_[n_++] = off;
    shown_sum_ += shown;
    lag_sum_ += shown_ns > content_ns ? shown_ns - content_ns : 0;
    if (n_ < kSteps)
      return std::nullopt;

    std::sort(off_.begin(), off_.end());
    Report r = r_;
    r.fps = 1e9 * kSteps / static_cast<double>(shown_sum_);
    r.off_p50_ms = ms(off_[kSteps / 2]);
    r.off_p90_ms = ms(off_[kSteps * 9 / 10]);
    r.lag_ms = ms(lag_sum_) / kSteps;
    r_ = Report{};
    n_ = 0;
    shown_sum_ = lag_sum_ = 0;
    return r;
  }

 private:
  static constexpr double ms(std::uint64_t ns) noexcept {
    return static_cast<double>(ns) / 1e6;
  }

  std::array<std::uint64_t, kSteps> off_{};
  std::size_t n_ = 0;
  std::uint64_t content_ = 0, shown_ = 0;
  std::uint64_t shown_sum_ = 0, lag_sum_ = 0;
  Report r_;
};

}  // namespace acl::wm

#endif  // ACL_WM_MOTION_STATS_H
