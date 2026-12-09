// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test code; the scenarios (straight track,
// standing still, outliers) after toyota-connected/ivi-homescreen's
// shared/tests/location/kalman_cv_test.cc (Apache-2.0). All tracks are
// made up here. No GPL-3.0 sources.
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "svc/location/kalman_cv.h"

using acl::svc::location::KalmanCv;
using acl::svc::location::LocationFix;
using acl::svc::location::LocationSink;
using acl::svc::location::LocationSource;
using acl::svc::location::make_filtered_source;
using acl::svc::location::parse_filter_spec;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kMPerDegLat = 111320.0;
// A made-up start: the middle of the Atlantic, nowhere anyone lives.
constexpr double kLat0 = 30.0;
constexpr double kLon0 = -40.0;
constexpr std::int64_t kT0 = 1'700'000'000'000;  // ms

double m_per_deg_lon(double lat) {
  return kMPerDegLat * std::cos(lat * kPi / 180.0);
}

// Normal noise that is the same on every standard library: splitmix64 and
// Box-Muller (std::normal_distribution is not portable).
struct Noise {
  std::uint64_t s;
  double uniform() {
    std::uint64_t z = (s += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    z ^= z >> 31;
    return (static_cast<double>(z >> 11) + 0.5) / 9007199254740992.0;
  }
  double normal() {
    return std::sqrt(-2.0 * std::log(uniform())) *
           std::cos(2.0 * kPi * uniform());
  }
};

LocationFix at(double east_m, double north_m, std::int64_t t_ms, double acc) {
  LocationFix f{};
  f.latitude = kLat0 + north_m / kMPerDegLat;
  f.longitude = kLon0 + east_m / m_per_deg_lon(kLat0);
  f.accuracy_m = acc;
  f.timestamp_ms = t_ms;
  return f;
}

double error_m(const LocationFix& f, double east_m, double north_m) {
  const double e = (f.longitude - kLon0) * m_per_deg_lon(kLat0) - east_m;
  const double n = (f.latitude - kLat0) * kMPerDegLat - north_m;
  return std::sqrt(e * e + n * n);
}

struct Rms {
  double raw = 0.0, filtered = 0.0;
  int n = 0;
};

// One fix a second along a track, with sigma metres of noise on each axis.
// The first `skip` fixes are left out of the error, while the filter settles.
template <typename Track>
Rms run(Track track,
        int seconds,
        double sigma,
        int skip,
        double* last_speed,
        double* last_bearing,
        double q = KalmanCv::kDefaultQ) {
  KalmanCv k(q);
  Noise noise{42};
  Rms r;
  double raw2 = 0.0, filt2 = 0.0;
  for (int i = 0; i <= seconds; ++i) {
    double e = 0.0, n = 0.0;
    track(i, &e, &n);
    const double me = e + sigma * noise.normal();
    const double mn = n + sigma * noise.normal();
    LocationFix out;
    k.update(at(me, mn, kT0 + i * 1000, sigma * 1.5096), &out);
    if (i >= skip) {
      raw2 += std::pow(error_m(at(me, mn, 0, 0), e, n), 2);
      filt2 += std::pow(error_m(out, e, n), 2);
      ++r.n;
    }
    if (last_speed != nullptr)
      *last_speed = out.speed_mps;
    if (last_bearing != nullptr)
      *last_bearing = out.has_bearing ? out.bearing_deg : -1.0;
  }
  r.raw = std::sqrt(raw2 / r.n);
  r.filtered = std::sqrt(filt2 / r.n);
  return r;
}

}  // namespace

TEST_CASE("kalman.cv: a straight track at 10 m/s is smoothed",
          "[location][kalman]") {
  double speed = 0.0, bearing = 0.0;
  // North-east at 10 m/s: 7.07 m/s on each axis, a bearing of 45 degrees.
  const Rms r = run(
      [](int i, double* e, double* n) {
        *e = 7.0710678 * i;
        *n = 7.0710678 * i;
      },
      120, 5.0, 10, &speed, &bearing);
  INFO("raw " << r.raw << " m, filtered " << r.filtered << " m");
  CHECK(r.filtered < 0.75 * r.raw);
  CHECK(std::fabs(speed - 10.0) < 1.5);
  CHECK(std::fabs(bearing - 45.0) < 10.0);
}

TEST_CASE("kalman.cv: standing still, the position stops wandering",
          "[location][kalman]") {
  const auto still = [](int, double* e, double* n) { *e = *n = 0.0; };
  // The default q is for a road vehicle: its velocity may drift, so standing
  // still is smoothed, but not much.
  double speed = 0.0, bearing = 0.0;
  Rms r = run(still, 300, 5.0, 30, &speed, &bearing);
  INFO("q=1: raw " << r.raw << " m, filtered " << r.filtered << " m, speed "
                   << speed);
  CHECK(r.filtered < 0.75 * r.raw);
  // A small q, for a device that stays put or walks.
  r = run(still, 300, 5.0, 30, &speed, &bearing, 0.01);
  INFO("q=0.01: raw " << r.raw << " m, filtered " << r.filtered << " m, speed "
                      << speed);
  CHECK(r.filtered < 0.45 * r.raw);
  CHECK(speed < 0.5);
  CHECK(bearing < 0.0);  // too slow for a direction of travel
}

TEST_CASE("kalman.cv: one outlier corrects nothing; three restart it",
          "[location][kalman]") {
  KalmanCv k;
  LocationFix out;
  std::int64_t t = kT0;
  for (int i = 0; i < 20; ++i, t += 1000)
    k.update(at(0, 0, t, 5.0), &out);
  CHECK(k.update(at(500, 0, t, 5.0), &out) == KalmanCv::Result::kRejected);
  CHECK(error_m(out, 0, 0) < 5.0);
  t += 1000;
  CHECK(k.update(at(500, 0, t, 5.0), &out) == KalmanCv::Result::kRejected);
  t += 1000;
  CHECK(k.update(at(500, 0, t, 5.0), &out) == KalmanCv::Result::kSeeded);
  CHECK(error_m(out, 500, 0) < 0.01);
}

TEST_CASE("kalman.cv: a fix older than the last is dropped",
          "[location][kalman]") {
  KalmanCv k;
  LocationFix out;
  CHECK(k.update(at(0, 0, kT0, 5.0), &out) == KalmanCv::Result::kSeeded);
  CHECK(k.update(at(1, 0, kT0 + 1000, 5.0), &out) ==
        KalmanCv::Result::kAccepted);
  LocationFix before = out;
  CHECK(k.update(at(2, 0, kT0 + 500, 5.0), &out) == KalmanCv::Result::kDropped);
  CHECK(out.latitude == before.latitude);
  CHECK(out.longitude == before.longitude);
}

TEST_CASE("kalman.cv: no accuracy, a bad one, and NaN positions",
          "[location][kalman]") {
  KalmanCv k;
  LocationFix out;
  LocationFix f = at(0, 0, kT0, 0.0);
  CHECK(k.update(f, &out) == KalmanCv::Result::kSeeded);
  CHECK(std::isfinite(out.accuracy_m));
  f = at(1, 0, kT0 + 1000, NAN);
  CHECK(k.update(f, &out) == KalmanCv::Result::kAccepted);
  CHECK(std::isfinite(out.latitude));
  CHECK(std::isfinite(out.accuracy_m));
  f.latitude = NAN;
  f.timestamp_ms += 1000;
  CHECK(k.update(f, &out) == KalmanCv::Result::kDropped);
}

TEST_CASE("kalman.cv: the plane moves on a long track without a jump",
          "[location][kalman]") {
  // 20 m/s north for 15 minutes: 18 km, past the 10 km re-anchoring.
  KalmanCv k;
  LocationFix out;
  double worst = 0.0;
  for (int i = 0; i <= 900; ++i) {
    k.update(at(0, 20.0 * i, kT0 + i * 1000, 3.0), &out);
    if (i > 10)
      worst = std::fmax(worst, error_m(out, 0, 20.0 * i));
  }
  INFO("worst error " << worst << " m");
  CHECK(worst < 1.0);
}

TEST_CASE("kalman.cv: near a pole the output stays finite",
          "[location][kalman]") {
  KalmanCv k;
  LocationFix out;
  for (int i = 0; i < 10; ++i) {
    LocationFix f{};
    f.latitude = 89.99999;
    f.longitude = static_cast<double>(i * 30);
    f.accuracy_m = 5.0;
    f.timestamp_ms = kT0 + i * 1000;
    k.update(f, &out);
    CHECK(std::isfinite(out.latitude));
    CHECK(std::isfinite(out.longitude));
  }
}

TEST_CASE("kalman.cv: the accuracy is never better than the fix's own",
          "[location][kalman]") {
  // Standing still, 60 fixes of 6 m: the covariance alone would shrink the
  // radius well below that.
  KalmanCv k(0.01);
  LocationFix out;
  for (int i = 0; i < 60; ++i) {
    LocationFix f{};
    f.latitude = 10.0;
    f.longitude = 20.0;
    f.accuracy_m = 6.0;
    f.timestamp_ms = kT0 + i * 1000;
    k.update(f, &out);
    CHECK(out.accuracy_m >= 6.0);
  }
  // A fix with no accuracy keeps the filter's radius, finite and above 0.
  LocationFix f{};
  f.latitude = 10.0;
  f.longitude = 20.0;
  f.accuracy_m = 0.0;
  f.timestamp_ms = kT0 + 60 * 1000;
  k.update(f, &out);
  CHECK(std::isfinite(out.accuracy_m));
  CHECK(out.accuracy_m > 0.0);
}

TEST_CASE("ACL_LOCATION_FILTER spec", "[location][kalman]") {
  double q = 0.0;
  CHECK(parse_filter_spec("kalman.cv", &q));
  CHECK(q == KalmanCv::kDefaultQ);
  CHECK(parse_filter_spec("kalman.cv?q=2.5", &q));
  CHECK(q == 2.5);
  CHECK(parse_filter_spec("kalman.cv?q=-1", &q));
  CHECK(q == KalmanCv::kDefaultQ);
  CHECK(parse_filter_spec("kalman.cv?q=abc", &q));
  CHECK(q == KalmanCv::kDefaultQ);
  CHECK_FALSE(parse_filter_spec("kalman.ctrv", &q));
  CHECK_FALSE(parse_filter_spec("kalman.cv?r=1", &q));
  CHECK_FALSE(parse_filter_spec("", &q));
}

namespace {
struct Feed final : LocationSource {
  const char* name() const override { return "feed"; }
  bool start(LocationSink sink) override {
    sink_ = std::move(sink);
    return true;
  }
  void stop() override { ++stops; }
  LocationSink sink_;
  int stops = 0;
};
}  // namespace

TEST_CASE("the filtered source keeps the name, drops old fixes, and stops",
          "[location][kalman]") {
  auto feed = std::make_unique<Feed>();
  Feed* f = feed.get();
  auto src = make_filtered_source(std::move(feed), 1.0);
  CHECK(std::string(src->name()) == "feed");
  std::vector<LocationFix> got;
  CHECK(src->start([&](const LocationFix& x) { got.push_back(x); }));
  f->sink_(at(0, 0, kT0, 5.0));
  f->sink_(at(1, 0, kT0 + 1000, 5.0));
  f->sink_(at(2, 0, kT0 + 500, 5.0));  // older: not delivered
  CHECK(got.size() == 2);
  CHECK(got[1].has_speed);
  src->stop();
  CHECK(f->stops >= 1);
}
