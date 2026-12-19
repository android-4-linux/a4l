// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test (GL plane present). No GPL-3.0 sources.
//
// The timing of a SurfaceView's GL on the plane (ACL_FRAME_STATS).

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>

#include "runtime/plane_stats.h"

using acl::runtime::PlaneStats;
using Catch::Approx;

namespace {
constexpr std::uint64_t kMs = 1'000'000;
constexpr std::uint64_t k60 = 16'666'667;
constexpr std::uint64_t kT0 = 5'000 * kMs;
}  // namespace

TEST_CASE("plane stats: a steady series", "[plane]") {
  PlaneStats s;
  std::optional<PlaneStats::Report> r;
  // 40 ms a frame: 25 in the app, 5 in the swap, 10 waiting. Every second
  // frame is shown.
  for (std::uint64_t i = 0; i <= PlaneStats::kFrames; ++i) {
    REQUIRE_FALSE(r.has_value());
    const std::uint64_t t = kT0 + i * 40 * kMs;
    r = s.add(t, t + 5 * kMs, t + 15 * kMs, static_cast<std::int64_t>(i / 2),
              k60);
  }
  REQUIRE(r.has_value());
  CHECK(r->fps == Approx(25.0));
  CHECK(r->p50_ms == Approx(40.0));
  CHECK(r->p99_ms == Approx(40.0));
  CHECK(r->max_ms == Approx(40.0));
  CHECK(r->late == PlaneStats::kFrames);
  CHECK(r->app_ms == Approx(25.0));
  CHECK(r->swap_ms == Approx(5.0));
  CHECK(r->wait_ms == Approx(10.0));
  CHECK(r->pauses == 0);
  CHECK(r->swaps == PlaneStats::kFrames);
  CHECK(r->shown == 60);
}

TEST_CASE("plane stats: a pause is counted and not timed", "[plane]") {
  PlaneStats s;
  std::optional<PlaneStats::Report> r;
  std::uint64_t t = kT0;
  for (std::uint64_t i = 0; i <= PlaneStats::kFrames + 1; ++i) {
    r = s.add(t, t + kMs, t + 2 * kMs, -1, k60);
    t += i == 50 ? 3'000 * kMs : 20 * kMs;
  }
  REQUIRE(r.has_value());
  CHECK(r->fps == Approx(50.0));
  CHECK(r->max_ms == Approx(20.0));
  CHECK(r->late == 0);
  CHECK(r->pauses == 1);
  CHECK(r->swaps == PlaneStats::kFrames + 1);
  CHECK(r->shown == -1);
}

TEST_CASE("plane stats: each report starts over", "[plane]") {
  PlaneStats s;
  std::uint64_t t = kT0;
  int reports = 0;
  for (std::uint64_t i = 0; i <= 2 * PlaneStats::kFrames; ++i) {
    const auto r =
        s.add(t, t + kMs, t + kMs, static_cast<std::int64_t>(i), k60);
    if (r) {
      ++reports;
      CHECK(r->max_ms == Approx(reports == 1 ? 100.0 : 10.0));
      CHECK(r->late == (reports == 1 ? PlaneStats::kFrames : 0));
      CHECK(r->shown == PlaneStats::kFrames);
    }
    t += (i < PlaneStats::kFrames ? 100 : 10) * kMs;
  }
  CHECK(reports == 2);
}

TEST_CASE("plane stats: another window starts a new series", "[plane]") {
  PlaneStats s;
  std::uint64_t t = kT0;
  for (int i = 0; i < 100; ++i, t += 10 * kMs)
    REQUIRE_FALSE(s.add(t, t, t, 0, k60));
  s.restart();
  for (std::size_t i = 0; i < PlaneStats::kFrames; ++i, t += 10 * kMs)
    REQUIRE_FALSE(s.add(t, t, t, 0, k60));
  CHECK(s.add(t, t, t, 0, k60).has_value());
}
