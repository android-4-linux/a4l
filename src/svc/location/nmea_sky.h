// SPDX-License-Identifier: Apache-2.0
// Provenance: original; NMEA 0183 sentence layout (GSV, GSA, GGA) as
// publicly documented; Android android.location.GnssStatus numbering from
// its API documentation. No GPL-3.0 sources.
//
// The satellites in view and the receiver's dilution of precision, read from
// one set of NMEA sentences: what a receiver behind ModemManager offers when
// GeoClue2 has the position (GeoClue2 passes neither on).
#ifndef ACL_SVC_LOCATION_NMEA_SKY_H
#define ACL_SVC_LOCATION_NMEA_SKY_H

#include <string_view>
#include <vector>

#include "svc/location/location.h"

namespace acl::svc::location {

// Whether `s` is "$" ... "*hh" with the checksum NMEA 0183 defines, and no
// longer than a receiver would send.
bool nmea_sentence_valid(std::string_view s);

// `text` cut at its line ends into the sentences that are valid; others are
// left out. The views point into `text`.
std::vector<std::string_view> nmea_split(std::string_view text);

struct NmeaSky {
  std::vector<Satellite> satellites;  // from GSV, `used` from GSA
  bool fix = false;                   // GGA quality > 0, or GSA 2D/3D
  float hdop = 0.0F;                  // horizontal dilution; 0 when not given
  // Every talker's GSV sentences are all there. False for a set read while
  // the receiver was part-way through writing them: some satellites are
  // missing from it.
  bool complete = true;
};

// Reads the GSV, GSA and GGA sentences among `sentences`, which are valid
// ones (nmea_split's). At most kMaxSatellites satellites are kept.
NmeaSky parse_nmea_sky(const std::vector<std::string_view>& sentences);

inline constexpr std::size_t kMaxSatellites = 96;

// A horizontal accuracy, in meters, for a fix with this dilution: the
// dilution times the range error of a single-band consumer receiver.
inline constexpr double kRangeErrorM = 5.0;
inline double accuracy_from_hdop(float hdop) {
  return static_cast<double>(hdop) * kRangeErrorM;
}

}  // namespace acl::svc::location

#endif  // ACL_SVC_LOCATION_NMEA_SKY_H
