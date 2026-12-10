// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; gpsd's JSON protocol as gpsd_json(5)
// documents it, and JSON as RFC 8259 defines it. The signal ids (sigid) are
// u-blox's, as gpsd (BSD-2-Clause) names them in the sig_xlate table of
// libgps/gpsutils.c and the sigid comment of include/gps.h, 3.27.5 (the
// id_map table of its gps/ubx.py puts GPS L5I at 5; its decoder uses 6, as
// here); the carrier frequencies are those of each system's public signal
// specification. No gpsd code. No GPL-3.0 sources.
#include "svc/location/gpsd_tpv.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <optional>
#include <string>

namespace acl::svc::location {
namespace {

// The longest string or number kept from a line; a longer one is read past.
constexpr std::size_t kMaxToken = 64;
// How deep a value that is skipped may nest. gpsd's objects nest two deep.
constexpr int kMaxDepth = 16;

// Reads one JSON object's members without building a tree: the members a4l
// wants are numbers and strings at the top level, and the rest is skipped.
class Scanner {
 public:
  explicit Scanner(std::string_view text) : s_(text) {}

  void skip_space() {
    while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\t' ||
                              s_[i_] == '\r' || s_[i_] == '\n'))
      ++i_;
  }
  bool take(char c) {
    if (i_ < s_.size() && s_[i_] == c) {
      ++i_;
      return true;
    }
    return false;
  }
  [[nodiscard]] char peek() const { return i_ < s_.size() ? s_[i_] : '\0'; }
  [[nodiscard]] bool at_end() const { return i_ >= s_.size(); }
  // true or false, to `out`.
  bool boolean(bool* out) {
    if (literal("true")) {
      *out = true;
      return true;
    }
    if (literal("false")) {
      *out = false;
      return true;
    }
    return false;
  }

  // A string, to `out` (its first kMaxToken characters). An escape that is
  // not one character of ASCII becomes '?': nothing a4l reads has one.
  bool string(std::string* out) {
    if (!take('"'))
      return false;
    if (out != nullptr)
      out->clear();
    while (i_ < s_.size()) {
      char c = s_[i_++];
      if (c == '"')
        return true;
      if (static_cast<unsigned char>(c) < 0x20)
        return false;  // a control character is not allowed in a string
      if (c == '\\') {
        if (i_ >= s_.size())
          return false;
        const char e = s_[i_++];
        switch (e) {
          case '"':
          case '\\':
          case '/':
            c = e;
            break;
          case 'b':
          case 'f':
          case 'n':
          case 'r':
          case 't':
            c = ' ';
            break;
          case 'u': {
            if (s_.size() - i_ < 4)
              return false;
            for (int k = 0; k < 4; ++k) {
              const char h = s_[i_ + static_cast<std::size_t>(k)];
              const bool hex = (h >= '0' && h <= '9') ||
                               (h >= 'a' && h <= 'f') || (h >= 'A' && h <= 'F');
              if (!hex)
                return false;
            }
            i_ += 4;
            c = '?';
            break;
          }
          default:
            return false;
        }
      }
      if (out != nullptr && out->size() < kMaxToken)
        out->push_back(c);
    }
    return false;  // no closing quote
  }

  // A number. Empty when the text here is not one, or is not finite.
  std::optional<double> number() {
    const std::size_t start = i_;
    while (i_ < s_.size() &&
           ((s_[i_] >= '0' && s_[i_] <= '9') || s_[i_] == '-' ||
            s_[i_] == '+' || s_[i_] == '.' || s_[i_] == 'e' || s_[i_] == 'E'))
      ++i_;
    const std::size_t len = i_ - start;
    if (len == 0 || len > kMaxToken)
      return std::nullopt;
    const std::string token(s_.substr(start, len));
    char* end = nullptr;
    const double v = std::strtod(token.c_str(), &end);
    if (end != token.c_str() + token.size() || !std::isfinite(v))
      return std::nullopt;
    return v;
  }

  // Any value, read past.
  bool skip_value(int depth = 0) {
    if (depth > kMaxDepth)
      return false;
    skip_space();
    const char c = peek();
    if (c == '"')
      return string(nullptr);
    if (c == '{' || c == '[') {
      const char close = c == '{' ? '}' : ']';
      ++i_;
      skip_space();
      if (take(close))
        return true;
      for (;;) {
        if (c == '{') {
          skip_space();
          if (!string(nullptr))
            return false;
          skip_space();
          if (!take(':'))
            return false;
        }
        if (!skip_value(depth + 1))
          return false;
        skip_space();
        if (take(close))
          return true;
        if (!take(','))
          return false;
      }
    }
    if (literal("true") || literal("false") || literal("null"))
      return true;
    return number().has_value();
  }

 private:
  bool literal(std::string_view word) {
    if (s_.substr(i_, word.size()) != word)
      return false;
    i_ += word.size();
    return true;
  }

  std::string_view s_;
  std::size_t i_ = 0;
};

// Days from 1970-01-01 to a date of the proleptic Gregorian calendar.
std::int64_t days_from_civil(std::int64_t y, int m, int d) {
  y -= m <= 2 ? 1 : 0;
  const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
  const auto yoe = static_cast<std::int64_t>(y - era * 400);
  const std::int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

// "YYYY-MM-DDTHH:MM:SS[.fff]Z" as milliseconds since the epoch.
std::optional<std::int64_t> epoch_ms_from_iso8601(std::string_view t) {
  auto digits = [&t](std::size_t at, std::size_t n) -> std::optional<int> {
    if (at + n > t.size())
      return std::nullopt;
    int v = 0;
    for (std::size_t k = 0; k < n; ++k) {
      const char c = t[at + k];
      if (c < '0' || c > '9')
        return std::nullopt;
      v = v * 10 + (c - '0');
    }
    return v;
  };
  if (t.size() < 20 || t[4] != '-' || t[7] != '-' || t[10] != 'T' ||
      t[13] != ':' || t[16] != ':' || t.back() != 'Z')
    return std::nullopt;
  const auto year = digits(0, 4), month = digits(5, 2), day = digits(8, 2);
  const auto hour = digits(11, 2), minute = digits(14, 2);
  const auto second = digits(17, 2);
  if (!year || !month || !day || !hour || !minute || !second)
    return std::nullopt;
  if (*month < 1 || *month > 12 || *day < 1 || *day > 31 || *hour > 23 ||
      *minute > 59 || *second > 60)
    return std::nullopt;
  std::int64_t ms = 0;
  if (t.size() > 20) {  // a fraction between the seconds and the Z
    if (t[19] != '.')
      return std::nullopt;
    std::int64_t scale = 100;
    for (std::size_t k = 20; k + 1 < t.size(); ++k) {
      if (t[k] < '0' || t[k] > '9')
        return std::nullopt;
      ms += (t[k] - '0') * scale;
      scale /= 10;
    }
  }
  const std::int64_t days = days_from_civil(*year, *month, *day);
  return ((days * 24 + *hour) * 60 + *minute) * 60 * 1000 +
         static_cast<std::int64_t>(*second) * 1000 + ms;
}

}  // namespace

bool fix_from_gpsd_line(std::string_view line, LocationFix* fix, int* mode) {
  if (mode != nullptr)
    *mode = -1;
  Scanner in(line);
  in.skip_space();
  if (!in.take('{'))
    return false;

  std::string cls, time;
  std::optional<double> tpv_mode, lat, lon, alt_hae, speed, track, eph, epx,
      epy;
  in.skip_space();
  if (!in.take('}')) {
    for (;;) {
      std::string key;
      in.skip_space();
      if (!in.string(&key))
        return false;
      in.skip_space();
      if (!in.take(':'))
        return false;
      in.skip_space();
      std::optional<double>* number = nullptr;
      if (key == "mode")
        number = &tpv_mode;
      else if (key == "lat")
        number = &lat;
      else if (key == "lon")
        number = &lon;
      else if (key == "altHAE")
        number = &alt_hae;
      else if (key == "speed")
        number = &speed;
      else if (key == "track")
        number = &track;
      else if (key == "eph")
        number = &eph;
      else if (key == "epx")
        number = &epx;
      else if (key == "epy")
        number = &epy;
      const bool text = key == "class" || key == "time";
      const char c = in.peek();
      const bool numeric = (c >= '0' && c <= '9') || c == '-';
      if (number != nullptr && numeric) {
        *number = in.number();
        if (!number->has_value())
          return false;
      } else if (text && c == '"') {
        if (!in.string(key == "class" ? &cls : &time))
          return false;
      } else if (!in.skip_value()) {
        return false;
      }
      in.skip_space();
      if (in.take('}'))
        break;
      if (!in.take(','))
        return false;
    }
  }
  in.skip_space();
  if (!in.at_end())
    return false;  // something after the object

  if (cls != "TPV")
    return false;
  const int m = tpv_mode && *tpv_mode >= 0 && *tpv_mode <= 3
                    ? static_cast<int>(*tpv_mode)
                    : 0;
  if (mode != nullptr)
    *mode = m;
  if (m < 2 || !lat || !lon || fix == nullptr)
    return false;
  if (*lat < -90.0 || *lat > 90.0 || *lon < -180.0 || *lon > 180.0)
    return false;

  LocationFix f{};
  f.latitude = *lat;
  f.longitude = *lon;
  if (eph && *eph > 0)
    f.accuracy_m = *eph;
  else if ((epx && *epx > 0) || (epy && *epy > 0))
    f.accuracy_m = std::max(epx.value_or(0.0), epy.value_or(0.0));
  // The height is the receiver's only with a 3D fix.
  if (m == 3 && alt_hae) {
    f.altitude_m = *alt_hae;
    f.has_altitude = true;
  }
  if (speed && *speed >= 0) {
    f.speed_mps = *speed;
    f.has_speed = true;
  }
  if (track && *track >= 0 && *track <= 360.0) {
    f.bearing_deg = *track == 360.0 ? 0.0 : *track;
    f.has_bearing = true;
  }
  const auto when = epoch_ms_from_iso8601(time);
  f.timestamp_ms =
      when ? *when : static_cast<std::int64_t>(std::time(nullptr)) * 1000;
  *fix = f;
  return true;
}

namespace {

// At most this many satellites are taken from one report: more than any
// receiver tracks, and a bound on what a line can make a4l hold.
constexpr std::size_t kMaxSatellites = 128;

// gpsd's gnssid (u-blox's numbering) as a GnssStatus constellation, or 0.
int constellation_from_gnssid(int gnssid) {
  switch (gnssid) {
    case 0:
      return 1;  // GPS
    case 1:
      return 2;  // SBAS
    case 2:
      return 6;  // Galileo
    case 3:
      return 5;  // BeiDou
    case 5:
      return 4;  // QZSS
    case 6:
      return 3;  // GLONASS
    case 7:
      return 7;  // NavIC
    default:
      return 0;  // IMES, or one gpsd adds later
  }
}

// The carrier of a signal, in Hz, from its GnssStatus constellation, gpsd's
// sigid (u-blox's numbering) and, for GLONASS, freqid (the frequency slot plus
// 7, 0 to 13). 0 for a signal this does not know.
float carrier_hz(int constellation, int sigid, int freqid) {
  constexpr float kL1 = 1575.42e6F;  // also E1, B1C, QZSS L1C/B
  constexpr float kL2 = 1227.60e6F;
  constexpr float kL5 = 1176.45e6F;   // also E5a, B2a, NavIC L5
  constexpr float kE5b = 1207.14e6F;  // also B2I
  switch (constellation) {
    case 1:  // GPS
      if (sigid == 0)
        return kL1;  // L1C/A
      if (sigid == 3 || sigid == 4)
        return kL2;  // L2C (CL, CM)
      if (sigid == 6 || sigid == 7)
        return kL5;  // L5 (I, Q)
      return 0.0F;
    case 4:  // QZSS
      if (sigid == 0 || sigid == 1 || sigid == 12)
        return kL1;  // L1C/A, L1S, L1C/B
      if (sigid == 4 || sigid == 5)
        return kL2;  // L2C (CM, CL)
      if (sigid == 8 || sigid == 9)
        return kL5;  // L5 (I, Q)
      return 0.0F;
    case 2:  // SBAS
      return sigid == 0 ? kL1 : 0.0F;
    case 6:  // Galileo
      if (sigid == 0 || sigid == 1)
        return kL1;  // E1 (C, B)
      if (sigid == 3 || sigid == 4)
        return kL5;  // E5a (I, Q)
      if (sigid == 5 || sigid == 6)
        return kE5b;  // E5b (I, Q)
      if (sigid >= 8 && sigid <= 10)
        return 1278.75e6F;  // E6 (B, C, A)
      return 0.0F;
    case 5:  // BeiDou
      if (sigid == 0 || sigid == 1)
        return 1561.098e6F;  // B1I (D1, D2)
      if (sigid == 2 || sigid == 3)
        return kE5b;  // B2I (D1, D2)
      if (sigid == 4 || sigid == 10)
        return 1268.52e6F;  // B3I (D1, D2)
      if (sigid == 5 || sigid == 6)
        return kL1;  // B1C (pilot, data)
      if (sigid == 7 || sigid == 8)
        return kL5;  // B2a (pilot, data)
      return 0.0F;
    case 7:  // NavIC
      return sigid == 0 ? kL5 : 0.0F;
    case 3: {  // GLONASS: FDMA, a frequency per slot k (-7 to 6)
      if (freqid < 0 || freqid > 13)
        return 0.0F;
      const double k = freqid - 7;
      if (sigid == 0)
        return static_cast<float>(1602.0e6 + k * 562.5e3);  // L1OF
      if (sigid == 2)
        return static_cast<float>(1246.0e6 + k * 437.5e3);  // L2OF
      return 0.0F;
    }
    default:
      return 0.0F;
  }
}

// One satellite object, with the signal it is: gpsd's sigid and freqid, or -1
// where the object has none.
struct Signal {
  Satellite sat;
  int sigid = -1;
  int freqid = -1;
};

// A receiver that reports signals sends a satellite once per band, with a
// sigid on all but its first band's (gpsd leaves out a sigid of 0). Each gets
// its carrier, so GnssStatus shows L1 and L2 of a satellite as two signals,
// as a dual-band phone does. Where no object has a sigid the receiver reports
// one entry a satellite and the carrier stays unknown. A signal on a later
// band with no signal strength is left out: the receiver lists such L2
// signals on and off, and the satellite is in view through its first band.
// Entries alike in system, number and carrier are one signal: the strongest
// is kept, used if any is.
std::vector<Satellite> signals(std::vector<Signal> in) {
  bool banded = false;
  for (const Signal& s : in)
    banded = banded || s.sigid >= 0;
  std::vector<Satellite> out;
  out.reserve(in.size());
  for (Signal& s : in) {
    if (banded && s.sigid > 0 && s.sat.cn0_dbhz <= 0 && !s.sat.used)
      continue;
    if (banded)
      s.sat.carrier_hz =
          carrier_hz(s.sat.constellation, s.sigid < 0 ? 0 : s.sigid, s.freqid);
    auto same = std::find_if(out.begin(), out.end(), [&](const Satellite& o) {
      return o.constellation == s.sat.constellation && o.svid == s.sat.svid &&
             o.carrier_hz == s.sat.carrier_hz;
    });
    if (same == out.end()) {
      out.push_back(s.sat);
      continue;
    }
    same->used = same->used || s.sat.used;
    if (s.sat.cn0_dbhz > same->cn0_dbhz) {
      same->cn0_dbhz = s.sat.cn0_dbhz;
      same->elevation_deg = s.sat.elevation_deg;
      same->azimuth_deg = s.sat.azimuth_deg;
    }
  }
  return out;
}

// A satellite's system and number, in GnssStatus's terms, from gpsd's gnssid
// and svid; or, from an older gpsd with only a PRN, from the PRN ranges
// gpsd_json(5) gives. False when it cannot be placed.
bool place(std::optional<double> gnssid,
           std::optional<double> svid,
           std::optional<double> prn,
           Satellite* s) {
  if (gnssid && svid) {
    const int c = constellation_from_gnssid(static_cast<int>(*gnssid));
    int n = static_cast<int>(*svid);
    if (c == 4 && n >= 1 && n <= 10)
      n += 192;  // QZSS: GnssStatus numbers it 193-202
    s->constellation = c;
    s->svid = n;
  } else if (prn) {
    const int p = static_cast<int>(*prn);
    if (p >= 1 && p <= 63) {
      s->constellation = 1, s->svid = p;
    } else if (p >= 64 && p <= 96) {
      s->constellation = 3, s->svid = p - 64;
    } else if (p >= 120 && p <= 158) {
      s->constellation = 2, s->svid = p;
    } else if (p >= 193 && p <= 199) {
      s->constellation = 4, s->svid = p;
    } else if (p >= 201 && p <= 263) {
      s->constellation = 5, s->svid = p - 200;
    } else if (p >= 301 && p <= 336) {
      s->constellation = 6, s->svid = p - 300;
    } else if (p >= 401 && p <= 414) {
      s->constellation = 7, s->svid = p - 400;
    } else {
      return false;
    }
  } else {
    return false;
  }
  return s->constellation != 0 && s->svid >= 1 && s->svid <= 255;
}

// One satellite object of a SKY report.
bool satellite(Scanner& in, std::vector<Signal>* out) {
  if (!in.take('{'))
    return false;
  std::optional<double> prn, gnssid, svid, el, az, ss, sigid, freqid;
  bool used = false;
  in.skip_space();
  if (!in.take('}')) {
    for (;;) {
      std::string key;
      in.skip_space();
      if (!in.string(&key))
        return false;
      in.skip_space();
      if (!in.take(':'))
        return false;
      in.skip_space();
      std::optional<double>* number = nullptr;
      if (key == "PRN")
        number = &prn;
      else if (key == "gnssid")
        number = &gnssid;
      else if (key == "svid")
        number = &svid;
      else if (key == "el")
        number = &el;
      else if (key == "az")
        number = &az;
      else if (key == "ss")
        number = &ss;
      else if (key == "sigid")
        number = &sigid;
      else if (key == "freqid")
        number = &freqid;
      const char c = in.peek();
      if (number != nullptr && ((c >= '0' && c <= '9') || c == '-')) {
        *number = in.number();
        if (!number->has_value())
          return false;
      } else if (key == "used" && (c == 't' || c == 'f')) {
        if (!in.boolean(&used))
          return false;
      } else if (!in.skip_value()) {
        return false;
      }
      in.skip_space();
      if (in.take('}'))
        break;
      if (!in.take(','))
        return false;
    }
  }
  Signal sig{};
  Satellite& s = sig.sat;
  if (!place(gnssid, svid, prn, &s) || out->size() >= kMaxSatellites)
    return true;  // read past, not taken
  if (sigid && *sigid >= 0 && *sigid <= 15)
    sig.sigid = static_cast<int>(*sigid);
  if (freqid && *freqid >= 0 && *freqid <= 13)
    sig.freqid = static_cast<int>(*freqid);
  // gpsd leaves out, or sends out of range, what it does not know.
  if (ss && *ss > 0 && *ss < 100)
    s.cn0_dbhz = static_cast<float>(*ss);
  if (el && *el >= -90 && *el <= 90)
    s.elevation_deg = static_cast<float>(*el);
  if (az && *az >= 0 && *az <= 360)
    s.azimuth_deg = static_cast<float>(*az == 360 ? 0 : *az);
  s.used = used;
  out->push_back(sig);
  return true;
}

}  // namespace

bool satellites_from_gpsd_line(std::string_view line,
                               std::vector<Satellite>* out,
                               bool* banded) {
  if (out == nullptr)
    return false;
  Scanner in(line);
  in.skip_space();
  if (!in.take('{'))
    return false;
  std::string cls;
  std::vector<Signal> sats;
  bool listed = false;
  in.skip_space();
  if (!in.take('}')) {
    for (;;) {
      std::string key;
      in.skip_space();
      if (!in.string(&key))
        return false;
      in.skip_space();
      if (!in.take(':'))
        return false;
      in.skip_space();
      if (key == "class" && in.peek() == '"') {
        if (!in.string(&cls))
          return false;
      } else if (key == "satellites" && in.peek() == '[') {
        in.take('[');
        listed = true;
        in.skip_space();
        if (!in.take(']')) {
          for (;;) {
            in.skip_space();
            if (!satellite(in, &sats))
              return false;
            in.skip_space();
            if (in.take(']'))
              break;
            if (!in.take(','))
              return false;
          }
        }
      } else if (!in.skip_value()) {
        return false;
      }
      in.skip_space();
      if (in.take('}'))
        break;
      if (!in.take(','))
        return false;
    }
  }
  in.skip_space();
  if (!in.at_end() || cls != "SKY" || !listed)
    return false;
  if (banded != nullptr)
    *banded = std::any_of(sats.begin(), sats.end(),
                          [](const Signal& s) { return s.sigid >= 0; });
  *out = signals(std::move(sats));
  return true;
}

bool parse_gpsd_endpoint(std::string_view text,
                         std::string* host,
                         std::string* port) {
  std::string_view h, p;
  if (!text.empty() && text.front() == '[') {  // [ipv6] or [ipv6]:port
    const std::size_t close = text.find(']');
    if (close == std::string_view::npos)
      return false;
    h = text.substr(1, close - 1);
    const std::string_view rest = text.substr(close + 1);
    if (!rest.empty()) {
      if (rest.front() != ':')
        return false;
      p = rest.substr(1);
    }
    if (h.empty())
      return false;
  } else {
    const std::size_t colon = text.find(':');
    if (colon != std::string_view::npos &&
        text.find(':', colon + 1) != std::string_view::npos)
      return false;  // a bare IPv6 address: which colon is the port's?
    h = text.substr(0, colon);
    if (colon != std::string_view::npos)
      p = text.substr(colon + 1);
  }
  for (const char c : p)
    if (c < '0' || c > '9')
      return false;
  if (p.size() > 5 || (!p.empty() && std::atoi(std::string(p).c_str()) > 65535))
    return false;
  for (const char c : h)
    if (static_cast<unsigned char>(c) <= 0x20 || c == '/')
      return false;
  *host = h.empty() ? "localhost" : std::string(h);
  *port = p.empty() ? "2947" : std::string(p);
  return true;
}

bool nmea_from_gpsd_line(std::string_view line, std::string_view* sentence) {
  while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
    line.remove_suffix(1);
  // "$", a talker and a type ("$GPRMC"), at the least.
  if (sentence == nullptr || line.size() < 6 || line.size() > kMaxNmea ||
      line.front() != '$')
    return false;
  for (const char c : line) {
    if (c < 0x20 || c > 0x7e)
      return false;
  }
  *sentence = line;
  return true;
}

bool SkyReports::keep(bool banded, std::vector<Satellite>* sats) {
  const bool kept = banded || !last_banded_;
  last_banded_ = banded;
  if (!kept || sats == nullptr)
    return kept;
  std::vector<Satellite> untracked;
  for (const Satellite& s : *sats) {
    if (s.cn0_dbhz <= 0 && !s.used)
      untracked.push_back(s);
  }
  if (untracked_banded_ != banded)
    last_untracked_.clear();
  for (const Satellite& was : last_untracked_) {
    const bool listed =
        std::any_of(sats->begin(), sats->end(), [&](const Satellite& s) {
          return s.constellation == was.constellation && s.svid == was.svid &&
                 s.carrier_hz == was.carrier_hz;
        });
    if (!listed)
      sats->push_back(was);
  }
  last_untracked_ = std::move(untracked);
  untracked_banded_ = banded;
  return kept;
}

}  // namespace acl::svc::location
