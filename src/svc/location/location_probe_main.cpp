// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l dev tool (mirrors svc/sensor/sensor_probe_main.cpp).
// Exercises the acl::svc::location hub (GeoClue2 / synthetic) with no JVM — the
// "one good example working". No GPL-3.0 sources.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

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

  const bool delivering = LocationHub::instance().start();
  std::printf("source=%s available=%d delivering=%d\n",
              LocationHub::instance().source_name(),
              LocationHub::instance().available(), delivering);
  std::fflush(stdout);

  for (int i = 0; i < seconds * 10 && count.load() < want; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

  LocationHub::instance().stop();
  std::printf("done (%d fix(es)), the last at %lldms\n", count.load(),
              last_ms.load());
  return count.load() > 0 ? 0 : 1;
}
