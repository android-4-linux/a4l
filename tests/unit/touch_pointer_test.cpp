// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test code. No GPL-3.0 sources.
#include <catch2/catch_test_macros.hpp>

#include "wm/touch_pointer.h"

using acl::wm::PointerInput;
using acl::wm::TouchPointers;
using Action = acl::wm::PointerInput::Action;

TEST_CASE("one finger is one pointer", "[wm][touch]") {
  TouchPointers t;
  CHECK_FALSE(t.active());

  const auto down = t.down(7, 10.0, 20.0, false);
  REQUIRE(down);
  CHECK(down->action == Action::Down);
  CHECK(down->x == 10.0F);
  CHECK(down->y == 20.0F);
  CHECK(down->count == 1);
  CHECK(down->contacts[0].id == 0);
  CHECK(t.active());

  CHECK_FALSE(t.frame());  // it has not moved
  t.motion(7, 11.0, 22.0);
  t.motion(8, 99.0, 99.0);  // not a finger that is down
  const auto move = t.frame();
  REQUIRE(move);
  CHECK(move->action == Action::Move);
  CHECK(move->x == 11.0F);
  CHECK(move->y == 22.0F);
  CHECK_FALSE(t.frame());  // told already

  // up has no position of its own: it is where the finger last was.
  CHECK_FALSE(t.up(8));
  const auto up = t.up(7);
  REQUIRE(up);
  CHECK(up->action == Action::Up);
  CHECK(up->x == 11.0F);
  CHECK(up->y == 22.0F);
  CHECK(up->count == 1);
  CHECK_FALSE(t.active());
  CHECK_FALSE(t.up(7));
}

TEST_CASE("two fingers move as one event, and the one that stays keeps its id",
          "[wm][touch]") {
  TouchPointers t;
  REQUIRE(t.down(40, 1.0, 2.0, false));
  const auto second = t.down(41, 3.0, 4.0, false);
  REQUIRE(second);
  CHECK(second->action == Action::PointerDown);
  CHECK(second->index == 1);
  CHECK(second->count == 2);
  CHECK(second->x == 3.0F);
  CHECK(second->contacts[0].x == 1.0F);
  CHECK(second->contacts[1].id == 1);
  CHECK_FALSE(t.down(41, 9.0, 9.0, false));  // down already

  t.motion(40, 10.0, 20.0);
  t.motion(41, 30.0, 40.0);
  const auto move = t.frame();
  REQUIRE(move);
  CHECK(move->count == 2);
  CHECK(move->contacts[0].x == 10.0F);
  CHECK(move->contacts[1].y == 40.0F);

  // The first lifts: the event still has both.
  const auto up = t.up(40);
  REQUIRE(up);
  CHECK(up->action == Action::PointerUp);
  CHECK(up->index == 0);
  CHECK(up->count == 2);
  t.motion(41, 31.0, 41.0);
  const auto rest = t.frame();
  REQUIRE(rest);
  CHECK(rest->count == 1);
  CHECK(rest->contacts[0].id == 1);
  CHECK(rest->x == 31.0F);

  // The next finger down takes the id that is free.
  const auto third = t.down(42, 5.0, 6.0, false);
  REQUIRE(third);
  CHECK(third->index == 1);
  CHECK(third->contacts[1].id == 0);
  REQUIRE(t.up(42));
  const auto last = t.up(41);
  REQUIRE(last);
  CHECK(last->action == Action::Up);
  CHECK(last->contacts[0].id == 1);
  CHECK_FALSE(t.active());
}

TEST_CASE("more fingers than an event holds are ignored", "[wm][touch]") {
  TouchPointers t;
  for (int i = 0; i < static_cast<int>(PointerInput::kMaxContacts); ++i)
    REQUIRE(t.down(i, i, i, false));
  CHECK_FALSE(t.down(99, 1.0, 1.0, false));
  CHECK_FALSE(t.up(99));
  const auto up = t.up(0);
  REQUIRE(up);
  CHECK(up->count == PointerInput::kMaxContacts);
  CHECK(t.down(99, 1.0, 1.0, false));
}

TEST_CASE("a finger does not take the pointer from a held mouse button",
          "[wm][touch]") {
  TouchPointers t;
  CHECK_FALSE(t.down(1, 1.0, 1.0, true));
  CHECK_FALSE(t.active());
  CHECK_FALSE(t.up(1));
  CHECK_FALSE(t.down(-1, 1.0, 1.0, false));  // not a contact id
}

TEST_CASE("a canceled touch ends the gesture", "[wm][touch]") {
  TouchPointers t;
  CHECK_FALSE(t.cancel());  // nothing down
  REQUIRE(t.down(3, 40.0, 50.0, false));
  REQUIRE(t.down(4, 60.0, 70.0, false));
  const auto c = t.cancel();
  REQUIRE(c);
  CHECK(c->action == Action::Cancel);
  CHECK(c->count == 2);
  CHECK_FALSE(t.active());
  CHECK_FALSE(t.cancel());
}
