// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test code. No GPL-3.0 sources.
#include <catch2/catch_test_macros.hpp>

#include "wm/back_gesture.h"

using acl::wm::BackGesture;
using acl::wm::PointerInput;
using Action = acl::wm::PointerInput::Action;

namespace {

constexpr float kWidth = 720.0F;
constexpr float kEdge = 48.0F;
constexpr float kTravel = 72.0F;

PointerInput finger(Action a, float x, float y, std::uint8_t count = 1) {
  PointerInput p{a, x, y};
  p.count = count;
  p.contacts[0] = {0, x, y};
  return p;
}

BackGesture::Out take(BackGesture& g, const PointerInput& p) {
  return g.take(p, kWidth, kEdge, kTravel);
}

}  // namespace

TEST_CASE("a swipe in from an edge is the back action", "[wm][back]") {
  for (const bool left : {true, false}) {
    BackGesture g;
    const float x0 = left ? 10.0F : kWidth - 10.0F;
    const float dir = left ? 1.0F : -1.0F;
    CHECK(take(g, finger(Action::Down, x0, 400.0F)).count == 0);
    CHECK(take(g, finger(Action::Move, x0 + dir * 30.0F, 402.0F)).count == 0);
    auto out = take(g, finger(Action::Move, x0 + dir * 90.0F, 410.0F));
    CHECK(out.count == 0);
    CHECK_FALSE(out.back);
    out = take(g, finger(Action::Up, x0 + dir * 120.0F, 410.0F));
    CHECK(out.count == 0);  // the app saw none of it
    CHECK(out.back);
    // and the next touch is a new one
    CHECK(take(g, finger(Action::Down, 300.0F, 300.0F)).count == 1);
  }
}

TEST_CASE("a swipe taken back to the edge is nothing", "[wm][back]") {
  BackGesture g;
  take(g, finger(Action::Down, 10.0F, 400.0F));
  take(g, finger(Action::Move, 120.0F, 400.0F));
  const auto out = take(g, finger(Action::Up, 20.0F, 400.0F));
  CHECK(out.count == 0);
  CHECK_FALSE(out.back);
}

TEST_CASE("a tap at an edge is the app's", "[wm][back]") {
  BackGesture g;
  CHECK(take(g, finger(Action::Down, 700.0F, 90.0F)).count == 0);
  CHECK(take(g, finger(Action::Move, 698.0F, 92.0F)).count == 0);
  const auto out = take(g, finger(Action::Up, 698.0F, 92.0F));
  REQUIRE(out.count == 2);
  CHECK(out.pass[0].action == Action::Down);
  CHECK(out.pass[0].x == 700.0F);
  CHECK(out.pass[1].action == Action::Up);
  CHECK_FALSE(out.back);
}

TEST_CASE("a scroll along an edge is the app's", "[wm][back]") {
  BackGesture g;
  take(g, finger(Action::Down, 20.0F, 400.0F));
  auto out = take(g, finger(Action::Move, 30.0F, 500.0F));
  REQUIRE(out.count == 2);
  CHECK(out.pass[0].action == Action::Down);
  CHECK(out.pass[1].action == Action::Move);
  // from here on it passes, however far in it goes
  out = take(g, finger(Action::Move, 300.0F, 600.0F));
  REQUIRE(out.count == 1);
  out = take(g, finger(Action::Up, 300.0F, 600.0F));
  REQUIRE(out.count == 1);
  CHECK_FALSE(out.back);
}

TEST_CASE("a second finger gives the touch to the app", "[wm][back]") {
  BackGesture g;
  take(g, finger(Action::Down, 20.0F, 400.0F));
  const auto out = take(g, finger(Action::PointerDown, 300.0F, 400.0F, 2));
  REQUIRE(out.count == 2);
  CHECK(out.pass[0].action == Action::Down);
  CHECK(out.pass[1].action == Action::PointerDown);
  CHECK(take(g, finger(Action::PointerUp, 300.0F, 400.0F, 2)).count == 1);
  CHECK(take(g, finger(Action::Up, 20.0F, 400.0F)).count == 1);
}

TEST_CASE("a touch away from the edges and a mouse pass as they come",
          "[wm][back]") {
  BackGesture g;
  CHECK(take(g, finger(Action::Down, 300.0F, 400.0F)).count == 1);
  // a drag that reaches the edge and comes back is still the app's
  CHECK(take(g, finger(Action::Move, 5.0F, 400.0F)).count == 1);
  auto out = take(g, finger(Action::Up, 200.0F, 400.0F));
  CHECK(out.count == 1);
  CHECK_FALSE(out.back);

  PointerInput mouse{Action::Down, 5.0F, 400.0F};
  CHECK(take(g, mouse).count == 1);
  mouse.action = Action::Move;
  mouse.x = 200.0F;
  CHECK(take(g, mouse).count == 1);
  mouse.action = Action::Up;
  out = take(g, mouse);
  CHECK(out.count == 1);
  CHECK_FALSE(out.back);
}

TEST_CASE("a cancelled swipe is no back", "[wm][back]") {
  BackGesture g;
  take(g, finger(Action::Down, 10.0F, 400.0F));
  take(g, finger(Action::Move, 120.0F, 400.0F));
  const auto out = take(g, finger(Action::Cancel, 120.0F, 400.0F));
  CHECK(out.count == 0);
  CHECK_FALSE(out.back);
  CHECK(take(g, finger(Action::Down, 300.0F, 300.0F)).count == 1);
}
