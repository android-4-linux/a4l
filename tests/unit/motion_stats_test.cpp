// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test (view tree present). No GPL-3.0 sources.
//
// How even motion is on the screen (ACL_FRAME_STATS).

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>

#include "wm/motion_stats.h"

using acl::wm::MotionStats;
using Catch::Approx;

namespace {
constexpr std::uint64_t k60 = 16'666'667;
constexpr std::uint64_t kT0 = 5'000'000'000;
}  // namespace

TEST_CASE("motion stats: every refresh, evenly", "[motion]") {
  MotionStats s;
  std::optional<MotionStats::Report> r;
  for (std::uint64_t i = 0; i <= MotionStats::kSteps; ++i) {
    REQUIRE_FALSE(r.has_value());
    r = s.add(kT0 + i * k60, kT0 + (i + 2) * k60, k60);
  }
  REQUIRE(r.has_value());
  CHECK(r->fps == Approx(60.0).margin(0.01));
  CHECK(r->one == MotionStats::kSteps);
  CHECK(r->two + r->more + r->still + r->uneven == 0);
  CHECK(r->off_p90_ms == Approx(0.0));
  CHECK(r->lag_ms == Approx(33.333).margin(0.01));
}

TEST_CASE("motion stats: in time, with uneven frame times", "[motion]") {
  MotionStats s;
  std::optional<MotionStats::Report> r;
  // Shown every refresh, and given the same frame time two and two.
  for (std::uint64_t i = 0; i <= MotionStats::kSteps; ++i)
    r = s.add(kT0 + i / 2 * 2 * k60, kT0 + (i + 3) * k60, k60);
  REQUIRE(r.has_value());
  CHECK(r->one == MotionStats::kSteps);
  CHECK(r->still == MotionStats::kSteps / 2);
  CHECK(r->uneven == MotionStats::kSteps);
  CHECK(r->off_p50_ms == Approx(16.667).margin(0.01));
}

TEST_CASE("motion stats: late frames, and pauses left out", "[motion]") {
  MotionStats s;
  std::optional<MotionStats::Report> r;
  std::uint64_t t = kT0;
  r = s.add(t, t + k60, k60);
  for (std::size_t i = 0; i < MotionStats::kSteps; ++i) {
    if (i % 40 == 20) {  // the finger rests
      t += 12 * k60;
      REQUIRE_FALSE(s.add(t, t + k60, k60).has_value());
    }
    t += (i % 4 == 0 ? 2 : i % 4 == 1 ? 3 : 1) * k60;
    r = s.add(t, t + k60, k60);
  }
  REQUIRE(r.has_value());
  CHECK(r->one == 60);
  CHECK(r->two == 30);
  CHECK(r->more == 30);
  CHECK(r->still == 0);
  CHECK(r->uneven == 0);
  CHECK(r->fps == Approx(60.0 * 4 / 7).margin(0.01));
}
