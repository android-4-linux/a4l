// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l dev tool (mirrors svc/sensor/sensor_probe_main.cpp).
// Exercises the acl::svc::location hub (GeoClue2 / synthetic) with no JVM — the
// "one good example working". No GPL-3.0 sources.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "svc/location/location.h"

// acl-location-probe [fixes [seconds]]: start the location hub and print
// fixes as they arrive. The source is what ACL_LOCATION picks (see
// location.h), or a fixed point via ACL_LOCATION_LATLON="lat,lon[,accM]".
// Exits after `fixes` fixes (3) or `seconds` seconds (10), and says when the
// last fix came, from the start.
int main(int argc, char** argv) {
  using namespace acl::svc::location;
  using Clock = std::chrono::steady_clock;

  const int want = argc > 1 ? std::max(1, std::atoi(argv[1])) : 3;
  const int seconds = argc > 2 ? std::max(1, std::atoi(argv[2])) : 10;
  const Clock::time_point begin = Clock::now();
  std::atomic<int> count{0};
  std::atomic<long long> last_ms{-1};
  LocationHub::instance().set_listener([&](const LocationFix& f) {
    last_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  Clock::now() - begin)
                  .count();
    std::printf("fix #%d: lat=%.6f lon=%.6f acc=%.1fm%s%s%s t=%lldms\n",
                ++count, f.latitude, f.longitude, f.accuracy_m,
                f.has_altitude ? "" : " (no-alt)",
                f.has_speed ? "" : " (no-speed)",
                f.has_bearing ? "" : " (no-bearing)",
                static_cast<long long>(f.timestamp_ms));
    std::fflush(stdout);
  });

  // Each change in the satellites in view, as constellation/svid, with a '*'
  // on those used in the fix, and "@<MHz>" where the band is known.
  std::string last_sky;
  LocationHub::instance().set_satellite_listener(
      [&](const std::vector<Satellite>& sats) {
        int used = 0;
        std::string list;
        for (const Satellite& s : sats) {
          used += s.used ? 1 : 0;
          list += ' ' + std::to_string(s.constellation) + '/' +
                  std::to_string(s.svid) + (s.used ? "*" : "");
          if (s.carrier_hz > 0) {
            char mhz[16];
            std::snprintf(mhz, sizeof(mhz), "@%.2f", s.carrier_hz / 1e6);
            list += mhz;
          }
        }
        if (list == last_sky)
          return;
        last_sky = list;
        std::printf("sky: %zu in view, %d used:%s\n", sats.size(), used,
                    list.c_str());
        std::fflush(stdout);
      });

  // Each NMEA sentence type the first time it comes ("nmea: GPRMC"), and how
  // many came. Never a sentence: it holds the position.
  std::vector<std::string> nmea_types;
  std::atomic<int> nmea_count{0};
  LocationHub::instance().set_nmea_listener([&](std::string_view s) {
    ++nmea_count;
    const std::string type(s.substr(1, s.find(',') - 1));
    if (std::find(nmea_types.begin(), nmea_types.end(), type) !=
        nmea_types.end())
      return;
    nmea_types.push_back(type);
    std::printf("nmea: %s\n", type.c_str());
    std::fflush(stdout);
  });

  const bool delivering = LocationHub::instance().start();
  std::printf("source=%s available=%d delivering=%d\n",
              LocationHub::instance().source_name(),
              LocationHub::instance().available(), delivering);
  std::fflush(stdout);

  for (int i = 0; i < seconds * 10 && count.load() < want; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

  LocationHub::instance().stop();
  if (nmea_count.load() > 0)
    std::printf("nmea: %d sentence(s)\n", nmea_count.load());
  std::printf("done (%d fix(es)), the last at %lldms\n", count.load(),
              last_ms.load());
  return count.load() > 0 ? 0 : 1;
}
