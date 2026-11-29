// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (test input driver). No GPL-3.0 sources.
//
// The test fling (ACL_TEST_FLING="cx,cy,dy,gap[,start]") the scroll benchmarks
// drive an app with. From `start`, a fling every `gap` frames: a Down at
// (cx,cy), four Moves that take the finger dy up (a negative dy moves it down),
// and an Up with the last Move.
//
// The driver is asked at every traversal, and a traversal does not always
// present a frame: the render thread may still be busy with the last one, or
// nothing changed. Each event is therefore handed out once, when it is due,
// counted in presented frames, or in milliseconds under ACL_TEST_MS, where a
// frame is 1/60 s. Worked out from the frame number instead, a step went out
// again at each traversal that presented nothing: two Downs, and Moves after
// the Up.
#ifndef ACL_RUNTIME_TEST_FLING_H
#define ACL_RUNTIME_TEST_FLING_H

#include <cstdio>

namespace acl::runtime {

struct FlingEvent {
  enum class Kind { Down, Move, Up } kind;
  float x, y;
};

class TestFling {
 public:
  static constexpr long kMoves = 4;
  static constexpr long kStart = 120;  // frames, as ACL_TEST_TAP's default

  // Takes the spec; stays inactive if there is none or it is not one.
  bool parse(const char* spec) noexcept {
    float x = 0, y = 0, dy = 0;
    long gap = 60, start = kStart;
    if (spec == nullptr ||
        std::sscanf(spec, "%f,%f,%f,%ld,%ld", &x, &y, &dy, &gap, &start) < 3 ||
        x < 0.f)
      return false;
    x_ = x;
    y_ = y;
    dy_ = dy;
    gap_ = gap > kMoves + 2 ? gap : 60;
    due_ = start >= 0 ? start : kStart;
    active_ = true;
    return true;
  }
  bool active() const noexcept { return active_; }

  // The events due at `now`, frames presented or, with `ms`, milliseconds:
  // none, one, or a Move and the Up. Each is handed out once, however often
  // this is asked.
  int step(long now, bool ms, FlingEvent out[2]) noexcept {
    if (!active_ || now < due_)
      return 0;
    if (next_ == 0) {
      out[0] = {FlingEvent::Kind::Down, x_, y_};
      began_ = now;
      next_ = 1;
      due_ = now + span(1, ms);
      return 1;
    }
    out[0] = {
        FlingEvent::Kind::Move, x_,
        y_ - dy_ * static_cast<float>(next_) / static_cast<float>(kMoves)};
    if (next_ < kMoves) {
      ++next_;
      due_ = now + span(1, ms);
      return 1;
    }
    out[1] = {FlingEvent::Kind::Up, x_, y_ - dy_};
    next_ = 0;
    due_ = began_ + span(gap_, ms);
    return 2;
  }

 private:
  static long span(long frames, bool ms) noexcept {
    return ms ? frames * 1000 / 60 : frames;
  }

  bool active_ = false;
  float x_ = 0, y_ = 0, dy_ = 0;
  long gap_ = 60;
  long due_ = kStart;  // when the next event is
  long began_ = 0;     // when this fling's Down went
  long next_ = 0;      // 0 the Down, 1..kMoves the Moves (the last with the Up)
};

}  // namespace acl::runtime

#endif  // ACL_RUNTIME_TEST_FLING_H
