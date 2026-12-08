// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; the gpsd-first, GeoClue-after-silence rule of
// toyota-connected/ivi-homescreen's location service
// (shared/src/location/fallback_source, Apache-2.0), re-implemented. No
// GPL-3.0 sources.
#ifndef ACL_SVC_LOCATION_FALLBACK_SOURCE_H
#define ACL_SVC_LOCATION_FALLBACK_SOURCE_H

#include <cstdint>
#include <functional>
#include <memory>

#include "svc/location/location.h"

namespace acl::svc::location {

// Milliseconds on a clock that only goes forward. Not set, CLOCK_MONOTONIC.
using MonotonicMs = std::function<std::int64_t()>;

// Two sources as one ("auto"): every fix of `primary` (gpsd) is delivered,
// and a fix of `secondary` (GeoClue2) only when `primary` has delivered none
// for more than `silence_ms`, or none at all. The test is made when the
// secondary's fix arrives, so no timer runs. Both are started and stopped
// together; started, it delivers if either does.
std::unique_ptr<LocationSource> make_fallback_source(
    std::unique_ptr<LocationSource> primary,
    std::unique_ptr<LocationSource> secondary,
    std::int64_t silence_ms = 5000,
    MonotonicMs clock = {});

}  // namespace acl::svc::location

#endif  // ACL_SVC_LOCATION_FALLBACK_SOURCE_H
