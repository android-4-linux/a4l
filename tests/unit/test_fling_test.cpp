// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test (test input driver). No GPL-3.0 sources.
//
// The test fling the scroll benchmarks use: each event once, however often the
// driver is asked. The defect this guards against sent a fling's Down twice,
// and Moves after its Up, when traversals ran without presenting (WhatsApp on
// the Pi).

#include <catch2/catch_test_macros.hpp>

#include "runtime/test_fling.h"

using acl::runtime::FlingEvent;
using acl::runtime::TestFling;
using Kind = acl::runtime::FlingEvent::Kind;

TEST_CASE("test fling: no spec, or not one, is inactive", "[fling]") {
  TestFling f;
  CHECK_FALSE(f.parse(nullptr));
  CHECK_FALSE(f.parse("240,600"));
  CHECK_FALSE(f.parse("-1,0,0"));
  CHECK_FALSE(f.active());
  FlingEvent ev[2];
  CHECK(f.step(100000, false, ev) == 0);
}

TEST_CASE("test fling: asked again before the next step is due, nothing",
          "[fling]") {
  TestFling f;
  REQUIRE(f.parse("240,600,300,45,1000"));
  FlingEvent ev[2];
  CHECK(f.step(999, false, ev) == 0);
  REQUIRE(f.step(1000, false, ev) == 1);
  CHECK(ev[0].kind == Kind::Down);
  // Traversals that presented nothing: the frame count has not moved.
  for (int i = 0; i < 5; ++i)
    CHECK(f.step(1000, false, ev) == 0);
  REQUIRE(f.step(1001, false, ev) == 1);
  CHECK(ev[0].kind == Kind::Move);
  CHECK(f.step(1001, false, ev) == 0);
}

TEST_CASE("test fling: a Down, four Moves, an Up, and the next a gap later",
          "[fling]") {
  TestFling f;
  REQUIRE(f.parse("240,600,300,45,1000"));
  FlingEvent ev[2];
  REQUIRE(f.step(1000, false, ev) == 1);
  CHECK(ev[0].kind == Kind::Down);
  CHECK(ev[0].x == 240.f);
  CHECK(ev[0].y == 600.f);
  const float ys[] = {525.f, 450.f, 375.f};
  for (int i = 0; i < 3; ++i) {
    REQUIRE(f.step(1001 + i, false, ev) == 1);
    CHECK(ev[0].kind == Kind::Move);
    CHECK(ev[0].y == ys[i]);
  }
  REQUIRE(f.step(1004, false, ev) == 2);
  CHECK(ev[0].kind == Kind::Move);
  CHECK(ev[0].y == 300.f);
  CHECK(ev[1].kind == Kind::Up);
  CHECK(ev[1].y == 300.f);
  for (long now = 1005; now < 1045; ++now)
    CHECK(f.step(now, false, ev) == 0);
  REQUIRE(f.step(1045, false, ev) == 1);
  CHECK(ev[0].kind == Kind::Down);
}

TEST_CASE("test fling: in milliseconds, a frame at 60 Hz apart", "[fling]") {
  TestFling f;
  REQUIRE(f.parse("100,200,-80,30,5000"));
  FlingEvent ev[2];
  REQUIRE(f.step(5003, true, ev) == 1);  // the first traversal past the start
  CHECK(ev[0].kind == Kind::Down);
  CHECK(f.step(5018, true, ev) == 0);
  REQUIRE(f.step(5019, true, ev) == 1);  // 16 ms after the Down
  CHECK(ev[0].kind == Kind::Move);
  CHECK(ev[0].y == 220.f);  // a negative dy moves the finger down
  REQUIRE(f.step(5040, true, ev) == 1);
  REQUIRE(f.step(5060, true, ev) == 1);
  REQUIRE(f.step(5080, true, ev) == 2);
  CHECK(ev[1].kind == Kind::Up);
  CHECK(ev[1].y == 280.f);
  // The next one 30 frames (500 ms) after the first Down.
  CHECK(f.step(5502, true, ev) == 0);
  REQUIRE(f.step(5503, true, ev) == 1);
  CHECK(ev[0].kind == Kind::Down);
}
