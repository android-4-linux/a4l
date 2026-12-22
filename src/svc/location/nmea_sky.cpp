// SPDX-License-Identifier: Apache-2.0
// Provenance: original; NMEA 0183 sentence layout (GSV, GSA, GGA, and the
// system and signal ids of version 4.10) as publicly documented; Android
// android.location.GnssStatus numbering from its API documentation. No
// GPL-3.0 sources.
#include "svc/location/nmea_sky.h"

#include <charconv>
#include <cstddef>
#include <system_error>

namespace acl::svc::location {

namespace {

// GnssStatus.CONSTELLATION_*.
enum : int {
  kUnknown = 0,
  kGps = 1,
  kSbas = 2,
  kGlonass = 3,
  kQzss = 4,
  kBeidou = 5,
  kGalileo = 6,
  kNavic = 7,
};

constexpr std::size_t kMaxSentence = 128;  // NMEA allows 82; some send more
constexpr float kL1Hz = 1575.42e6F;

int hex(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  return -1;
}

// The fields between '$' and '*', the first being the talker and type.
std::vector<std::string_view> fields_of(std::string_view s) {
  std::vector<std::string_view> out;
  s = s.substr(1, s.size() - 4);
  std::size_t at = 0;
  for (;;) {
    const std::size_t comma = s.find(',', at);
    if (comma == std::string_view::npos) {
      out.push_back(s.substr(at));
      return out;
    }
    out.push_back(s.substr(at, comma - at));
    at = comma + 1;
  }
}

bool to_int(std::string_view s, int* out) {
  if (s.empty())
    return false;
  const auto r = std::from_chars(s.data(), s.data() + s.size(), *out);
  return r.ec == std::errc{} && r.ptr == s.data() + s.size();
}

// A decimal such as "1.2" or "07"; from_chars for float is not in every
// libc++ a4l builds with.
bool to_float(std::string_view s, float* out) {
  if (s.empty() || s.size() > 12)
    return false;
  double v = 0.0;
  double scale = 0.0;
  for (const char c : s) {
    if (c == '.' && scale == 0.0) {
      scale = 1.0;
      continue;
    }
    if (c < '0' || c > '9')
      return false;
    v = v * 10.0 + (c - '0');
    if (scale != 0.0)
      scale *= 10.0;
  }
  *out = static_cast<float>(scale != 0.0 ? v / scale : v);
  return true;
}

int constellation_of_talker(std::string_view talker) {
  if (talker == "GP")
    return kGps;
  if (talker == "GL")
    return kGlonass;
  if (talker == "GA")
    return kGalileo;
  if (talker == "GB" || talker == "BD")
    return kBeidou;
  if (talker == "GQ" || talker == "QZ")
    return kQzss;
  if (talker == "GI")
    return kNavic;
  return kUnknown;  // GN: more than one system
}

// The system id NMEA 4.10 adds to GSA.
int constellation_of_system(int id) {
  switch (id) {
    case 1:
      return kGps;
    case 2:
      return kGlonass;
    case 3:
      return kGalileo;
    case 4:
      return kBeidou;
    case 5:
      return kQzss;
    case 6:
      return kNavic;
    default:
      return kUnknown;
  }
}

// An NMEA satellite number as GnssStatus names it. NMEA puts SBAS at 33-64
// and GLONASS at 65-96 whatever the talker; some receivers offset Galileo by
// 300 and BeiDou by 200 or 400. False for a number no system uses.
bool to_gnss_id(int hint, int prn, int* constellation, int* svid) {
  if (prn <= 0)
    return false;
  if (prn >= 193 && prn <= 202 &&
      (hint == kUnknown || hint == kGps || hint == kQzss)) {
    *constellation = kQzss;
    *svid = prn;
    return true;
  }
  if (hint == kUnknown || hint == kGps || hint == kGlonass) {
    if (prn >= 65 && prn <= 96) {
      *constellation = kGlonass;
      *svid = prn - 64;
      return true;
    }
  }
  if (hint == kUnknown || hint == kGps || hint == kSbas) {
    if (prn >= 33 && prn <= 64) {
      *constellation = kSbas;
      *svid = prn + 87;
      return true;
    }
    if (prn > 32)
      return false;
    *constellation = kGps;
    *svid = prn;
    return true;
  }
  int id = prn;
  if (hint == kGalileo && id > 300)
    id -= 300;
  if (hint == kBeidou && id > 400)
    id -= 400;
  else if (hint == kBeidou && id > 200)
    id -= 200;
  if (hint == kQzss && id <= 10)
    id += 192;  // GnssStatus numbers QZSS from 193
  if (id > 63 && hint != kQzss)
    return false;
  *constellation = hint;
  *svid = id;
  return true;
}

struct Used {
  int constellation;
  int svid;
};

// How many GSV sentences a talker says it sends, and how many came.
struct GsvCount {
  std::string_view talker;
  int total = 0;
  int seen = 0;
};

void read_gsv(const std::vector<std::string_view>& f,
              std::vector<Satellite>* sats,
              std::vector<GsvCount>* counts) {
  // talker+GSV, sentences, this one, in view, then four fields a satellite,
  // and with NMEA 4.10 one signal id after them.
  if (f.size() < 4)
    return;
  const std::string_view talker = f[0].substr(0, 2);
  int total = 0;
  if (to_int(f[1], &total) && total > 0) {
    GsvCount* c = nullptr;
    for (GsvCount& k : *counts) {
      if (k.talker == talker)
        c = &k;
    }
    if (c == nullptr && counts->size() < 8) {
      counts->push_back(GsvCount{talker, total, 0});
      c = &counts->back();
    }
    if (c != nullptr)
      ++c->seen;
  }
  const int hint = constellation_of_talker(talker);
  const std::size_t rest = f.size() - 4;
  int signal = 0;
  if (rest % 4 == 1)
    to_int(f.back(), &signal);
  for (std::size_t i = 4; i + 3 < f.size(); i += 4) {
    if (sats->size() >= kMaxSatellites)
      return;
    int prn = 0;
    Satellite s{};
    if (!to_int(f[i], &prn) ||
        !to_gnss_id(hint, prn, &s.constellation, &s.svid))
      continue;
    to_float(f[i + 1], &s.elevation_deg);
    to_float(f[i + 2], &s.azimuth_deg);
    to_float(f[i + 3], &s.cn0_dbhz);
    // Signal 1 is L1 C/A for GPS, SBAS and QZSS; other systems number their
    // signals differently, and GLONASS has a frequency a satellite.
    if (signal == 1 && (s.constellation == kGps || s.constellation == kSbas ||
                        s.constellation == kQzss))
      s.carrier_hz = kL1Hz;
    sats->push_back(s);
  }
}

void read_gsa(const std::vector<std::string_view>& f,
              std::vector<Used>* used,
              NmeaSky* sky) {
  // talker+GSA, mode, fix (1 none, 2 2D, 3 3D), twelve satellites, PDOP,
  // HDOP, VDOP, and with NMEA 4.10 the system id.
  if (f.size() < 18)
    return;
  int fix = 0;
  if (!to_int(f[2], &fix) || fix < 2)
    return;
  sky->fix = true;
  int hint = constellation_of_talker(f[0].substr(0, 2));
  int system = 0;
  if (f.size() >= 19 && to_int(f[18], &system) &&
      constellation_of_system(system) != kUnknown)
    hint = constellation_of_system(system);
  for (std::size_t i = 3; i < 15; ++i) {
    int prn = 0;
    Used u{};
    if (to_int(f[i], &prn) && to_gnss_id(hint, prn, &u.constellation, &u.svid))
      used->push_back(u);
  }
  float hdop = 0.0F;
  if (sky->hdop == 0.0F && to_float(f[16], &hdop) && hdop > 0.0F &&
      hdop < 100.0F)
    sky->hdop = hdop;
}

void read_gga(const std::vector<std::string_view>& f, NmeaSky* sky) {
  // talker+GGA, time, latitude, N/S, longitude, E/W, quality, satellites
  // used, HDOP, ...
  if (f.size() < 9)
    return;
  int quality = 0;
  if (!to_int(f[6], &quality) || quality <= 0)
    return;
  sky->fix = true;
  float hdop = 0.0F;
  if (to_float(f[8], &hdop) && hdop > 0.0F && hdop < 100.0F)
    sky->hdop = hdop;  // the fix's own figure, over a GSA's
}

}  // namespace

bool nmea_sentence_valid(std::string_view s) {
  // "$" + talker and type (5) + "*hh" at the least.
  if (s.size() < 9 || s.size() > kMaxSentence || s[0] != '$' ||
      s[s.size() - 3] != '*')
    return false;
  const int hi = hex(s[s.size() - 2]);
  const int lo = hex(s[s.size() - 1]);
  if (hi < 0 || lo < 0)
    return false;
  unsigned sum = 0;
  for (std::size_t i = 1; i + 3 < s.size(); ++i) {
    const char c = s[i];
    if (c < 0x20 || c > 0x7e || c == '$' || c == '*')
      return false;
    sum ^= static_cast<unsigned char>(c);
  }
  return sum == static_cast<unsigned>(hi * 16 + lo);
}

std::vector<std::string_view> nmea_split(std::string_view text) {
  std::vector<std::string_view> out;
  std::size_t at = 0;
  while (at < text.size()) {
    std::size_t end = text.find_first_of("\r\n", at);
    if (end == std::string_view::npos)
      end = text.size();
    const std::string_view line = text.substr(at, end - at);
    if (nmea_sentence_valid(line))
      out.push_back(line);
    at = end + 1;
  }
  return out;
}

NmeaSky parse_nmea_sky(const std::vector<std::string_view>& sentences) {
  NmeaSky sky;
  std::vector<Used> used;
  std::vector<GsvCount> counts;
  for (const std::string_view s : sentences) {
    const std::vector<std::string_view> f = fields_of(s);
    if (f.empty() || f[0].size() != 5)
      continue;
    const std::string_view type = f[0].substr(2);
    if (type == "GSV")
      read_gsv(f, &sky.satellites, &counts);
    else if (type == "GSA")
      read_gsa(f, &used, &sky);
    else if (type == "GGA")
      read_gga(f, &sky);
  }
  for (const GsvCount& c : counts) {
    if (c.seen != c.total)
      sky.complete = false;
  }
  for (Satellite& s : sky.satellites) {
    for (const Used& u : used) {
      if (u.constellation == s.constellation && u.svid == s.svid) {
        s.used = true;
        break;
      }
    }
  }
  return sky;
}

}  // namespace acl::svc::location
