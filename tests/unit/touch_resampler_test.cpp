// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test code. No GPL-3.0 sources.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

#include "wm/touch_resampler.h"

using acl::wm::PointerInput;
using acl::wm::TouchResampler;
using Action = acl::wm::PointerInput::Action;
using Catch::Approx;

namespace {
constexpr std::int64_t kMs = TouchResampler::kMs;

PointerInput finger(Action a, float y) {
  PointerInput p{a, 10.0F, y};
  p.count = 1;
  p.contacts[0] = {0, 10.0F, y};
  return p;
}
}  // namespace

TEST_CASE("a frame between two reports gets the place between them",
          "[wm][touch]") {
  TouchResampler r;
  auto down = finger(Action::Down, 0);
  r.pass(down, 0);
  r.add(finger(Action::Move, 10), 10 * kMs);
  r.add(finger(Action::Move, 20), 20 * kMs);
  const auto got = r.take(20 * kMs);  // wants 15 ms
  REQUIRE(got.size() == 2);
  CHECK(got[0].at.y == 10.0F);
  CHECK(got[1].at.y == Approx(15.0F));
  CHECK(got[1].at.contacts[0].y == Approx(15.0F));
  CHECK(got[1].time_ns == 15 * kMs);
  CHECK(r.waiting());  // the report of 20 ms is for the next frame
}

TEST_CASE("past the newest report the place is predicted, and not far",
          "[wm][touch]") {
  TouchResampler r;
  auto down = finger(Action::Down, 0);
  r.pass(down, 0);
  r.add(finger(Action::Move, 10), 10 * kMs);
  const auto got = r.take(100 * kMs);
  REQUIRE(got.size() == 2);
  CHECK(got[1].time_ns == 15 * kMs);  // half a step on
  CHECK(got[1].at.y == Approx(15.0F));

  // Lifted before the place that was made up: it does not go back.
  auto up = finger(Action::Up, 12);
  r.pass(up, 14 * kMs);
  CHECK(up.y == Approx(15.0F));
}

TEST_CASE("nothing is made up from reports far apart", "[wm][touch]") {
  TouchResampler r;
  auto down = finger(Action::Down, 0);
  r.pass(down, 0);
  r.add(finger(Action::Move, 10), 50 * kMs);
  CHECK(r.take(60 * kMs).size() == 1);
}

TEST_CASE("a report too new for the frame waits", "[wm][touch]") {
  TouchResampler r;
  r.add(finger(Action::Move, 10), 18 * kMs);
  CHECK(r.take(20 * kMs).empty());
  CHECK(r.waiting());
  CHECK(r.flush().size() == 1);
  CHECK_FALSE(r.waiting());
}

TEST_CASE("an even finger goes in even steps", "[wm][touch]") {
  // 1 px a ms, reported each 11 ms, at 60 frames a second.
  TouchResampler r;
  auto down = finger(Action::Down, 0);
  r.pass(down, 0);
  std::int64_t report = 11 * kMs;
  float raw_was = 0, was = 0, raw = 0;
  float raw_lo = 1e9F, raw_hi = 0, lo = 1e9F, hi = 0;
  for (int i = 1; i <= 60; ++i) {
    const std::int64_t frame = i * 16667 * (kMs / 1000);
    for (; report <= frame; report += 11 * kMs) {
      raw = static_cast<float>(report / kMs);
      r.add(finger(Action::Move, raw), report);
    }
    const auto got = r.take(frame);
    REQUIRE_FALSE(got.empty());
    for (std::size_t k = 1; k < got.size(); ++k)
      CHECK(got[k].time_ns >= got[k - 1].time_ns);
    const float at = got.back().at.y;
    if (i > 3) {
      raw_lo = std::min(raw_lo, raw - raw_was);
      raw_hi = std::max(raw_hi, raw - raw_was);
      lo = std::min(lo, at - was);
      hi = std::max(hi, at - was);
    }
    raw_was = raw;
    was = at;
  }
  CHECK(raw_hi - raw_lo > 10.0F);  // 11 px, then 22
  CHECK(hi - lo < 1.0F);  // not 0: how far ahead is predicted has a limit
}
