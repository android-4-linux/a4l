// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code. The method and its limits are those of AOSP's
// InputConsumer (frameworks/native/libs/input/InputTransport.cpp, Apache-2.0).
// No GPL-3.0 sources.
#ifndef ACL_WM_TOUCH_RESAMPLER_H
#define ACL_WM_TOUCH_RESAMPLER_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "wm/present.h"

namespace acl::wm {

// A touchscreen reports at a rate of its own. Handed on as they come, one frame
// has two moves and the next has one, and what follows the finger goes in
// uneven steps. Here the moves wait for the frame, which gets them together
// and, last, where the fingers were a fixed time before it: between two
// reports, or a little past the newest.
class TouchResampler {
 public:
  struct Sample {
    std::int64_t time_ns;
    PointerInput at;
  };

  static constexpr std::int64_t kMs = 1000000;
  static constexpr std::int64_t kLatency = 5 * kMs;     // before the frame
  static constexpr std::int64_t kMinDelta = 2 * kMs;    // between two reports
  static constexpr std::int64_t kMaxDelta = 20 * kMs;   // to predict from
  static constexpr std::int64_t kMaxPredict = 8 * kMs;  // past the newest
  static constexpr std::size_t kMaxWaiting = 64;

  [[nodiscard]] bool waiting() const noexcept { return !waiting_.empty(); }
  // No room for another move: flush() first.
  [[nodiscard]] bool full() const noexcept {
    return waiting_.size() >= kMaxWaiting;
  }

  void add(const PointerInput& move, std::int64_t time_ns) {
    waiting_.push_back({time_ns, move});
  }

  // The moves for the frame at `frame_ns`, oldest first. Empty where all of
  // them are for a later one.
  std::vector<Sample> take(std::int64_t frame_ns) {
    const std::int64_t want = frame_ns - kLatency;
    std::size_t n = 0;
    while (n < waiting_.size() && waiting_[n].time_ns <= want)
      ++n;
    std::vector<Sample> out = consume(n);
    if (out.empty())
      return out;
    const Sample now = *newest_;
    const Sample* other = nullptr;
    std::int64_t at = want;
    if (!waiting_.empty()) {
      other = &waiting_.front();
      if (other->time_ns - now.time_ns < kMinDelta)
        return out;
    } else if (before_) {
      other = &*before_;
      const std::int64_t delta = now.time_ns - other->time_ns;
      if (delta < kMinDelta || delta > kMaxDelta)
        return out;
      at = std::min(at, now.time_ns + std::min(delta / 2, kMaxPredict));
    }
    if (other == nullptr || at <= out.back().time_ns ||
        !same_fingers(now.at, other->at))
      return out;
    const float f = static_cast<float>(at - now.time_ns) /
                    static_cast<float>(other->time_ns - now.time_ns);
    Sample made{at, now.at};
    for (std::size_t i = 0; i < made.at.count; ++i) {
      auto& c = made.at.contacts[i];
      const auto& o = other->at.contacts[i];
      // A finger that rests is left where it was last said to be.
      if (before_ && same_place(now.at, before_->at, i) && made_ &&
          same_fingers(made_->at, now.at)) {
        c = made_->at.contacts[i];
        continue;
      }
      c.x += (o.x - c.x) * f;
      c.y += (o.y - c.y) * f;
    }
    settle(made.at);
    made_ = made;
    out.push_back(made);
    return out;
  }

  // What waits, as it is: another finger comes, or one goes.
  std::vector<Sample> flush() { return consume(waiting_.size()); }

  // An event that is not a move, after flush(). A finger that goes does so from
  // where the app was last told it is, and not from behind that.
  void pass(PointerInput& ev, std::int64_t time_ns) {
    correct(ev, time_ns);
    before_.reset();
    made_.reset();
    newest_.reset();
    if (ev.action == PointerInput::Action::Down)
      newest_ = Sample{time_ns, ev};
  }

 private:
  std::vector<Sample> consume(std::size_t n) {
    std::vector<Sample> out;
    out.reserve(n + 1);
    for (std::size_t i = 0; i < n; ++i) {
      const Sample raw = waiting_[i];
      Sample told = raw;
      before_ = newest_;
      newest_ = raw;
      correct(told.at, told.time_ns);
      if (made_)
        told.time_ns = std::max(told.time_ns, made_->time_ns);
      out.push_back(told);
    }
    waiting_.erase(waiting_.begin(),
                   waiting_.begin() + static_cast<std::ptrdiff_t>(n));
    return out;
  }

  // A report from before the place that was made up would take the finger back.
  void correct(PointerInput& ev, std::int64_t time_ns) const {
    if (!made_ || time_ns >= made_->time_ns)
      return;
    for (std::size_t i = 0; i < ev.count; ++i)
      for (std::size_t k = 0; k < made_->at.count; ++k)
        if (made_->at.contacts[k].id == ev.contacts[i].id)
          ev.contacts[i] = made_->at.contacts[k];
    settle(ev);
  }

  static void settle(PointerInput& ev) {
    if (ev.count > 0 && ev.index < ev.count) {
      ev.x = ev.contacts[ev.index].x;
      ev.y = ev.contacts[ev.index].y;
    }
  }

  static bool same_fingers(const PointerInput& a, const PointerInput& b) {
    if (a.count != b.count)
      return false;
    for (std::size_t i = 0; i < a.count; ++i)
      if (a.contacts[i].id != b.contacts[i].id)
        return false;
    return true;
  }

  static bool same_place(const PointerInput& a,
                         const PointerInput& b,
                         std::size_t i) {
    return same_fingers(a, b) && a.contacts[i].x == b.contacts[i].x &&
           a.contacts[i].y == b.contacts[i].y;
  }

  std::vector<Sample> waiting_;
  std::optional<Sample> newest_, before_;  // the last two reports handed on
  std::optional<Sample> made_;             // the last place that was made up
};

}  // namespace acl::wm

#endif  // ACL_WM_TOUCH_RESAMPLER_H
