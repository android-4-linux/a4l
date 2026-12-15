// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test. No GPL-3.0 sources.
//
// wm::to_monotonic_ns: a presentation time on the compositor's clock, on
// CLOCK_MONOTONIC.

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstdlib>

#include "wm/present_clock.h"

using acl::wm::clock_ns;
using acl::wm::to_monotonic_ns;

namespace {
constexpr std::int64_t kTolerance =
    5'000'000;  // a busy machine, between two reads

std::int64_t off_by(clockid_t clock, std::int64_t ago) {
  const std::int64_t mono = clock_ns(CLOCK_MONOTONIC);
  const std::int64_t there = clock_ns(clock);
  const auto got = static_cast<std::int64_t>(
      to_monotonic_ns(static_cast<std::uint64_t>(there - ago), clock));
  return std::llabs(got - (mono - ago));
}
}  // namespace

TEST_CASE("a CLOCK_MONOTONIC presentation time is unchanged", "[wm]") {
  CHECK(to_monotonic_ns(123'456'789, CLOCK_MONOTONIC) == 123'456'789);
}

TEST_CASE("a time on another clock is the same moment on CLOCK_MONOTONIC",
          "[wm]") {
  // CLOCK_REALTIME is decades from CLOCK_MONOTONIC, so a missing conversion
  // cannot pass; CLOCK_MONOTONIC_RAW is what Weston's headless backend uses.
  for (const clockid_t clock : {CLOCK_REALTIME, CLOCK_MONOTONIC_RAW}) {
    CHECK(off_by(clock, 0) < kTolerance);
    CHECK(off_by(clock, 16'666'667) < kTolerance);   // a frame ago
    CHECK(off_by(clock, -16'666'667) < kTolerance);  // a frame from now
  }
}

TEST_CASE("a clock the kernel does not have gives now", "[wm]") {
  const std::int64_t before = clock_ns(CLOCK_MONOTONIC);
  const auto got = static_cast<std::int64_t>(to_monotonic_ns(1, 9999));
  CHECK(got >= before);
  CHECK(got <= clock_ns(CLOCK_MONOTONIC));
}
