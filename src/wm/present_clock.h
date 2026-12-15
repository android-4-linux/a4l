// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; wp_presentation.clock_id as the
// presentation-time protocol describes it. No GPL-3.0 sources.
//
// The time of a presented frame on CLOCK_MONOTONIC. A compositor stamps its
// feedback on the clock it names with wp_presentation.clock_id, which need not
// be CLOCK_MONOTONIC: Weston's headless backend takes CLOCK_MONOTONIC_RAW.
// System.nanoTime, the Choreographer and Chromium's TimeTicks are all
// CLOCK_MONOTONIC, and the two drift apart as NTP slews one of them, by half a
// second within minutes of a boot in one case.
#ifndef ACL_WM_PRESENT_CLOCK_H_
#define ACL_WM_PRESENT_CLOCK_H_

#include <time.h>

#include <cstdint>

namespace acl::wm {

inline std::int64_t clock_ns(clockid_t clock) noexcept {
  timespec ts{};
  if (::clock_gettime(clock, &ts) != 0)
    return -1;
  return static_cast<std::int64_t>(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

// `t`, a time on `clock`, on CLOCK_MONOTONIC. Now, for a clock this kernel does
// not have.
inline std::uint64_t to_monotonic_ns(std::uint64_t t,
                                     clockid_t clock) noexcept {
  if (clock == CLOCK_MONOTONIC)
    return t;
  const std::int64_t before = clock_ns(CLOCK_MONOTONIC);
  const std::int64_t there = clock_ns(clock);
  const std::int64_t after = clock_ns(CLOCK_MONOTONIC);
  if (there < 0)
    return static_cast<std::uint64_t>(after);
  const std::int64_t here = before + (after - before) / 2;
  return static_cast<std::uint64_t>(here +
                                    (static_cast<std::int64_t>(t) - there));
}

}  // namespace acl::wm

#endif  // ACL_WM_PRESENT_CLOCK_H_
