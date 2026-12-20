// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test code. No GPL-3.0 sources.
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "svc/location/fallback_source.h"
#include "svc/location/location.h"
#include "svc/location/replay_source.h"

using acl::svc::location::LocationFix;
using acl::svc::location::LocationSink;
using acl::svc::location::LocationSource;
using acl::svc::location::make_fallback_source;
using acl::svc::location::make_location_source;
using acl::svc::location::parse_replay_spec;
using acl::svc::location::replay_gap_ms;
using acl::svc::location::ReplayOptions;

namespace {
// A source the test feeds by hand.
struct Fake final : LocationSource {
  explicit Fake(const char* n, bool ok = true) : n_(n), ok_(ok) {}
  const char* name() const override { return n_; }
  bool start(LocationSink sink) override {
    sink_ = std::move(sink);
    ++starts;
    return ok_;
  }
  void stop() override { ++stops; }
  void give(double lat) {
    LocationFix f{};
    f.latitude = lat;
    if (sink_)
      sink_(f);
  }
  const char* n_;
  bool ok_;
  LocationSink sink_;
  int starts = 0, stops = 0;
};

struct Rig {
  std::int64_t now = 1000;
  Fake* gpsd = nullptr;
  Fake* geoclue = nullptr;
  std::vector<double> got;
  std::unique_ptr<LocationSource> source;

  explicit Rig(bool gpsd_ok = true, bool geoclue_ok = true) {
    auto g = std::make_unique<Fake>("gpsd", gpsd_ok);
    auto c = std::make_unique<Fake>("geoclue2", geoclue_ok);
    gpsd = g.get();
    geoclue = c.get();
    source = make_fallback_source(std::move(g), std::move(c), 5000,
                                  [this] { return now; });
  }
  bool start() {
    return source->start(
        [this](const LocationFix& f) { got.push_back(f.latitude); });
  }
};
}  // namespace

TEST_CASE("a replay spec is a path and flags", "[location][replay]") {
  std::string path;
  ReplayOptions o;
  REQUIRE(parse_replay_spec("drive.jsonl", &path, &o));
  CHECK(path == "drive.jsonl");
  CHECK_FALSE(o.fast);
  CHECK_FALSE(o.loop);
  REQUIRE(parse_replay_spec("/tmp/d.jsonl?fast", &path, &o));
  CHECK(path == "/tmp/d.jsonl");
  CHECK(o.fast);
  CHECK_FALSE(o.loop);
  REQUIRE(parse_replay_spec("d.jsonl?loop,fast", &path, &o));
  CHECK(o.fast);
  CHECK(o.loop);
  REQUIRE(parse_replay_spec("d.jsonl?loop&realtime", &path, &o));
  CHECK_FALSE(o.fast);
  CHECK(o.loop);
  CHECK_FALSE(parse_replay_spec("", &path, &o));
  CHECK_FALSE(parse_replay_spec("?fast", &path, &o));
  CHECK_FALSE(parse_replay_spec("d.jsonl?slow", &path, &o));
}

TEST_CASE("the replay waits the recorded gap, or a second",
          "[location][replay]") {
  CHECK(replay_gap_ms(1000, 1200) == 200);
  CHECK(replay_gap_ms(1000, 61000) == 60000);
  CHECK(replay_gap_ms(1000, 61001) == 1000);  // a pause in the recording
  CHECK(replay_gap_ms(1000, 1000) == 1000);   // the same time twice
  CHECK(replay_gap_ms(5000, 1000) == 1000);   // back in time
}

TEST_CASE("the fixed point repeats with the time it is, until stopped",
          "[location][synthetic]") {
  REQUIRE(::setenv("ACL_LOCATION_LATLON", "1.5,2.5,7", 1) == 0);
  const auto source = make_location_source();
  ::unsetenv("ACL_LOCATION_LATLON");
  REQUIRE(std::string_view(source->name()) == "synthetic");
  // Shared: the source's thread may still hold the sink after stop().
  struct Seen {
    std::mutex m;
    std::condition_variable cv;
    std::vector<LocationFix> fixes;
  };
  const auto seen = std::make_shared<Seen>();
  REQUIRE(source->start([seen](const LocationFix& f) {
    const std::lock_guard<std::mutex> lock(seen->m);
    seen->fixes.push_back(f);
    seen->cv.notify_all();
  }));
  std::unique_lock<std::mutex> lock(seen->m);
  CHECK(seen->fixes.size() == 1);
  REQUIRE(seen->cv.wait_for(lock, std::chrono::seconds(20),
                            [&] { return seen->fixes.size() >= 3; }));
  CHECK(seen->fixes[2].latitude == 1.5);
  CHECK(seen->fixes[2].longitude == 2.5);
  CHECK(seen->fixes[2].accuracy_m == 7.0);
  CHECK(seen->fixes[2].timestamp_ms >= seen->fixes[0].timestamp_ms + 1500);
  lock.unlock();
  source->stop();
  lock.lock();
  const std::size_t after = seen->fixes.size();
  // One may have been on its way.
  seen->cv.wait_for(lock, std::chrono::milliseconds(2500),
                    [&] { return seen->fixes.size() > after + 1; });
  CHECK(seen->fixes.size() <= after + 1);
}

TEST_CASE("auto delivers gpsd's fixes and GeoClue's only after silence",
          "[location][auto]") {
  Rig r;
  CHECK(std::string(r.source->name()) == "auto");
  REQUIRE(r.start());
  CHECK(r.gpsd->starts == 1);
  CHECK(r.geoclue->starts == 1);

  // No gpsd fix yet: GeoClue's is used.
  r.geoclue->give(1);
  // gpsd has one: GeoClue's are not, for 5 s after it.
  r.gpsd->give(2);
  r.now += 3000;
  r.geoclue->give(3);
  r.now += 2000;  // exactly 5 s
  r.geoclue->give(4);
  r.gpsd->give(5);
  // 5 s and a bit with nothing from gpsd: GeoClue's again.
  r.now += 5001;
  r.geoclue->give(6);
  // gpsd is back.
  r.gpsd->give(7);
  r.geoclue->give(8);
  CHECK(r.got == std::vector<double>{1, 2, 5, 6, 7});

  r.source->stop();
  CHECK(r.gpsd->stops >= 1);
  CHECK(r.geoclue->stops >= 1);
  // A fix on its way in after the stop goes nowhere.
  r.gpsd->give(9);
  r.geoclue->give(10);
  CHECK(r.got.size() == 5);
}

TEST_CASE("auto delivers if either of its sources does", "[location][auto]") {
  CHECK(Rig(true, false).start());
  CHECK(Rig(false, true).start());
  CHECK_FALSE(Rig(false, false).start());
}
