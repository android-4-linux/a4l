// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; gpsd's JSON stream as gpsd_json(5) documents
// it, as `gpspipe -w` records it; the replay source of toyota-connected/
// ivi-homescreen's location service (shared/src/location/file_source,
// Apache-2.0), re-implemented. No GPL-3.0 sources.
#ifndef ACL_SVC_LOCATION_REPLAY_SOURCE_H
#define ACL_SVC_LOCATION_REPLAY_SOURCE_H

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "svc/location/location.h"

namespace acl::svc::location {

struct ReplayOptions {
  bool fast = false;  // no waiting between fixes; else at the recorded pace
  bool loop = false;  // from the start again at the end
};

// "<path>[?<flags>]", flags `fast`, `realtime` (the default) and `loop`,
// separated by `,` or `&`. False for an empty path or a flag that is none of
// these.
bool parse_replay_spec(std::string_view spec,
                       std::string* path,
                       ReplayOptions* options);

// The wait between two recorded fixes, from their recorded times: the
// difference, or a second where it is not a sensible one (not after the one
// before, or more than a minute after it).
std::int64_t replay_gap_ms(std::int64_t previous_ms, std::int64_t this_ms);

// Fixes from a capture of gpsd's stream (`gpspipe -w > drive.jsonl`): each TPV
// report with a position, in order. A fix is stamped with the time it was
// recorded, moved so the first is the time the replay started: the spacing is
// the recorded one at either pace, and the times go on across a loop.
// Null when the file cannot be read.
std::unique_ptr<LocationSource> make_replay_source(std::string path,
                                                   ReplayOptions options);

}  // namespace acl::svc::location

#endif  // ACL_SVC_LOCATION_REPLAY_SOURCE_H
