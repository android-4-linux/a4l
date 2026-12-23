// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; the back gesture as Android's gesture
// navigation documents it for users (a swipe in from the left or right edge).
// No GPL-3.0 sources.
#ifndef ACL_WM_BACK_GESTURE_H
#define ACL_WM_BACK_GESTURE_H

#include <array>
#include <cmath>
#include <cstddef>

#include "wm/present.h"

namespace acl::wm {

// The back action of a touchscreen with no back key: one finger that comes
// down at the left or right edge of the window and moves inward. A phone
// shell has no key for it, and a window with no back arrow of its own
// (a calculator, a sign-in page) could not be left.
//
// A touch that starts at an edge is held until it is known which it is:
//  - moved inward by `travel`, more across than along: a back swipe. The app
//    sees none of it; `back` is set when the finger lifts still that far in.
//  - lifted where it came down: a tap. The app gets its Down and Up then.
//  - moved along the edge, a second finger, or a cancel: the app's. It gets
//    the held Down, then everything else as it comes.
// A press held still at the edge reaches the app only when it moves or lifts.
// A mouse (no contacts) is never held.
class BackGesture {
 public:
  struct Out {
    std::array<PointerInput, 2> pass{};  // for the app, in order
    std::size_t count = 0;
    bool back = false;
  };

  // `width`, `edge` and `travel` in the units of the event's coordinates.
  Out take(const PointerInput& p,
           float width,
           float edge,
           float travel) noexcept {
    using Action = PointerInput::Action;
    Out out;
    const auto pass = [&out](const PointerInput& e) {
      out.pass[out.count++] = e;
    };
    if (p.count == 0) {  // a mouse
      pass(p);
      return out;
    }
    switch (state_) {
      case State::Idle:
        if (p.action == Action::Down && p.count == 1 &&
            (p.x < edge || p.x >= width - edge)) {
          state_ = State::Held;
          held_ = p;
          from_left_ = p.x < edge;
          return out;
        }
        if (p.action == Action::Down)
          state_ = State::Passing;
        pass(p);
        return out;
      case State::Held: {
        if (p.action == Action::Move) {
          const float in = inward(p);
          const float along = std::fabs(p.y - held_.y);
          if (in >= travel && in > along) {
            state_ = State::Swiping;
            return out;
          }
          if (along < travel && in > -travel)
            return out;  // not known yet
        }
        pass(held_);
        pass(p);
        state_ = p.action == Action::Up || p.action == Action::Cancel
                     ? State::Idle
                     : State::Passing;
        return out;
      }
      case State::Swiping:
        if (p.action == Action::Up) {
          out.back = inward(p) >= travel;
          state_ = State::Idle;
        } else if (p.action == Action::Cancel) {
          state_ = State::Idle;
        }
        return out;
      case State::Passing:
        pass(p);
        if (p.action == Action::Up || p.action == Action::Cancel)
          state_ = State::Idle;
        return out;
    }
    return out;
  }

 private:
  enum class State { Idle, Held, Swiping, Passing };

  [[nodiscard]] float inward(const PointerInput& p) const noexcept {
    return from_left_ ? p.x - held_.x : held_.x - p.x;
  }

  State state_ = State::Idle;
  PointerInput held_{};
  bool from_left_ = false;
};

}  // namespace acl::wm

#endif  // ACL_WM_BACK_GESTURE_H
