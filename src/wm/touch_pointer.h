// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; the wl_touch events as the Wayland protocol
// documents them, and android.view.MotionEvent's documented actions. No
// GPL-3.0 sources.
#ifndef ACL_WM_TOUCH_POINTER_H
#define ACL_WM_TOUCH_POINTER_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "wm/present.h"

namespace acl::wm {

// A touchscreen's contacts as the PointerInputs of one gesture: the first
// finger's Down, a PointerDown and a PointerUp for each further one, and the
// last finger's Up. Each carries every finger that is down, in the order they
// came. A finger keeps the lowest pointer id free when it came down, as Android
// numbers them; the compositor's own ids can be any number.
class TouchPointers {
 public:
  // True while a finger is down.
  [[nodiscard]] bool active() const noexcept { return count_ > 0; }

  // `busy`: something else (a mouse button) holds the pointer down.
  std::optional<PointerInput> down(std::int32_t id,
                                   double x,
                                   double y,
                                   bool busy) noexcept {
    if ((!active() && busy) || id < 0 || count_ == at_.size() || find(id) >= 0)
      return std::nullopt;
    std::uint32_t used = 0;
    for (std::size_t i = 0; i < count_; ++i)
      used |= 1U << static_cast<unsigned>(at_[i].id);
    std::int32_t slot = 0;
    while ((used >> static_cast<unsigned>(slot) & 1U) != 0)
      ++slot;
    ids_[count_] = id;
    at_[count_] = {slot, static_cast<float>(x), static_cast<float>(y)};
    ++count_;
    return event(count_ == 1 ? PointerInput::Action::Down
                             : PointerInput::Action::PointerDown,
                 count_ - 1);
  }

  // Fingers that move together are told of one by one: frame() has the Move.
  void motion(std::int32_t id, double x, double y) noexcept {
    const int i = find(id);
    if (i < 0)
      return;
    at_[static_cast<std::size_t>(i)].x = static_cast<float>(x);
    at_[static_cast<std::size_t>(i)].y = static_cast<float>(y);
    moved_ = true;
  }

  // The Move for the motion since the last event, if there was any. Asked for
  // at each wl_touch.frame, and before a down or an up.
  std::optional<PointerInput> frame() noexcept {
    if (!moved_ || !active())
      return std::nullopt;
    return event(PointerInput::Action::Move, 0);
  }

  // wl_touch.up carries no position: the finger lifts where it last was.
  std::optional<PointerInput> up(std::int32_t id) noexcept {
    const int found = find(id);
    if (found < 0)
      return std::nullopt;
    const auto i = static_cast<std::size_t>(found);
    const PointerInput ev = event(count_ == 1 ? PointerInput::Action::Up
                                              : PointerInput::Action::PointerUp,
                                  i);
    --count_;
    for (std::size_t k = i; k < count_; ++k) {
      at_[k] = at_[k + 1];
      ids_[k] = ids_[k + 1];
    }
    return ev;
  }

  // The compositor took the gesture.
  std::optional<PointerInput> cancel() noexcept {
    if (!active())
      return std::nullopt;
    const PointerInput ev = event(PointerInput::Action::Cancel, 0);
    count_ = 0;
    return ev;
  }

 private:
  [[nodiscard]] int find(std::int32_t id) const noexcept {
    for (std::size_t i = 0; i < count_; ++i)
      if (ids_[i] == id)
        return static_cast<int>(i);
    return -1;
  }
  PointerInput event(PointerInput::Action a, std::size_t index) noexcept {
    moved_ = false;
    PointerInput ev{a, at_[index].x, at_[index].y};
    ev.count = static_cast<std::uint8_t>(count_);
    ev.index = static_cast<std::uint8_t>(index);
    ev.contacts = at_;
    return ev;
  }

  std::array<PointerInput::Contact, PointerInput::kMaxContacts> at_{};
  std::array<std::int32_t, PointerInput::kMaxContacts> ids_{};  // wl_touch's
  std::size_t count_ = 0;
  bool moved_ = false;
};

}  // namespace acl::wm

#endif  // ACL_WM_TOUCH_POINTER_H
