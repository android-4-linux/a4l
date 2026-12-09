// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; gpsd's JSON protocol as gpsd_json(5)
// documents it (the TPV object and its fields). No gpsd code. No GPL-3.0
// sources.
#ifndef ACL_SVC_LOCATION_GPSD_TPV_H
#define ACL_SVC_LOCATION_GPSD_TPV_H

#include <string>
#include <string_view>
#include <vector>

#include "svc/location/location.h"

namespace acl::svc::location {

// One line of what gpsd sends a watcher. True, with `fix` filled, when the
// line is a TPV report that has a position: mode 2 (2D) or 3 (3D) and a
// latitude and longitude in range. Any other line (VERSION, DEVICES, SKY, a
// TPV with no fix yet, something that is not a JSON object) is false.
// `mode`, when given, gets the TPV's mode, or -1 if the line is not a TPV.
//
// What is taken: lat, lon; altHAE as the altitude (the height above the WGS84
// ellipsoid, which is what android.location.Location's altitude is); speed
// (m/s); track (degrees from true north); eph, else the larger of epx and
// epy, as the accuracy; time (UTC, ISO 8601), else the time now.
bool fix_from_gpsd_line(std::string_view line,
                        LocationFix* fix,
                        int* mode = nullptr);

// "host", "host:port", ":port" or "[ipv6]:port" as a host and a port for
// getaddrinfo. An empty host is localhost and an empty port 2947, gpsd's.
// False for something that is none of these.
// The satellites of a gpsd SKY report, in GnssStatus's terms. False when
// the line is not a SKY report with a "satellites" list (gpsd sends some
// with counts only). A satellite of a system GnssStatus has no number for,
// or with no number a4l can place, is left out. A receiver that reports
// signals gives an entry per band, each with its carrier_hz; see the .cpp.
bool satellites_from_gpsd_line(std::string_view line,
                               std::vector<Satellite>* out);

// An NMEA sentence, as gpsd sends a watcher that asked for "nmea" and as a
// capture of that has it. True, with `sentence` pointing into `line`, when
// the line is "$", then printable ASCII only, at most kMaxNmea characters
// with its line end taken off. Anything else (a JSON report, an AIS "!"
// line, a control or 8-bit character) is false.
inline constexpr std::size_t kMaxNmea = 200;
bool nmea_from_gpsd_line(std::string_view line, std::string_view* sentence);

bool parse_gpsd_endpoint(std::string_view text,
                         std::string* host,
                         std::string* port);

}  // namespace acl::svc::location

#endif  // ACL_SVC_LOCATION_GPSD_TPV_H
