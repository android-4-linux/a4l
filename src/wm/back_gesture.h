// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; the back and home gestures as Android's
// gesture navigation documents them for users (a swipe in from the left or
// right edge; a swipe up from the bottom edge). No GPL-3.0 sources.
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
//
// The home action is the same from the bottom edge, where the caller says it
// is on: one finger that comes down there and moves up. It is longer, three
// times `travel`, as a list is often dragged from the bottom of a screen; a
// swipe lifted short of that is nobody's. An app cannot keep the user in: it
// sees none of the swipe. `home` is set when the finger lifts.
class BackGesture {
 public:
  struct Out {
    std::array<PointerInput, 2> pass{};  // for the app, in order
    std::size_t count = 0;
    bool back = false;
    bool home = false;
  };

  // `width`, `edge`, `travel` and `height` in the units of the event's
  // coordinates. `home_on`: whether a touch that comes down at the bottom
  // edge may be the home swipe; read only for such a touch.
  Out take(const PointerInput& p,
           float width,
           float edge,
           float travel,
           float height = 0.0F,
           bool home_on = false) noexcept {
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
        if (p.action == Action::Down && p.count == 1 && home_on &&
            height > 0.0F && p.y >= height - edge) {
          state_ = State::Held;
          held_ = p;
          from_ = From::Bottom;
          return out;
        }
        if (p.action == Action::Down && p.count == 1 &&
            (p.x < edge || p.x >= width - edge)) {
          state_ = State::Held;
          held_ = p;
          from_ = p.x < edge ? From::Left : From::Right;
          return out;
        }
        if (p.action == Action::Down)
          state_ = State::Passing;
        pass(p);
        return out;
      case State::Held: {
        if (p.action == Action::Move) {
          const float in = inward(p);
          const float along = from_ == From::Bottom ? std::fabs(p.x - held_.x)
                                                    : std::fabs(p.y - held_.y);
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
          if (from_ == From::Bottom)
            out.home = inward(p) >= 3.0F * travel;
          else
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

  enum class From { Left, Right, Bottom };

  [[nodiscard]] float inward(const PointerInput& p) const noexcept {
    switch (from_) {
      case From::Left:
        return p.x - held_.x;
      case From::Right:
        return held_.x - p.x;
      case From::Bottom:
        return held_.y - p.y;
    }
    return 0.0F;
  }

  State state_ = State::Idle;
  PointerInput held_{};
  From from_ = From::Left;
};

}  // namespace acl::wm

#endif  // ACL_WM_BACK_GESTURE_H
