// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; the gpsd-first, GeoClue-after-silence rule of
// toyota-connected/ivi-homescreen's location service
// (shared/src/location/fallback_source, Apache-2.0), re-implemented. No
// GPL-3.0 sources.
#include "svc/location/fallback_source.h"

#include <time.h>

#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "log/log.h"

namespace acl::svc::location {
namespace {
constexpr const char* kTag = "acl.svc.location";
constexpr std::int64_t kNever = std::numeric_limits<std::int64_t>::min();

std::int64_t monotonic_ms() {
  struct timespec ts{};
  ::clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<std::int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

// What both sources' threads share. Each delivers on its own thread; the sink
// is called outside the lock, as the hub's sink takes the hub's lock, which
// stop() is called under.
struct Shared {
  std::mutex m;
  LocationSink sink;
  MonotonicMs clock;
  std::int64_t silence_ms = 0;
  std::int64_t last_primary = kNever;
  bool on_secondary = false;
  std::string primary_name, secondary_name;

  void from_primary(const LocationFix& f) {
    LocationSink out;
    {
      const std::lock_guard<std::mutex> lk(m);
      last_primary = clock();
      if (on_secondary) {
        on_secondary = false;
        log::i(kTag, "auto: {} has a fix again; {} fixes are not used",
               primary_name, secondary_name);
      }
      out = sink;
    }
    if (out)
      out(f);
  }

  void from_secondary(const LocationFix& f) {
    LocationSink out;
    {
      const std::lock_guard<std::mutex> lk(m);
      const std::int64_t now = clock();
      if (last_primary != kNever && now - last_primary <= silence_ms)
        return;
      if (!on_secondary) {
        on_secondary = true;
        // Before the primary's first fix there is no wait: say so, and give
        // the real gap after one.
        if (last_primary == kNever)
          log::i(kTag, "auto: no fix from {} yet; using {}", primary_name,
                 secondary_name);
        else
          log::i(kTag, "auto: no fix from {} for {} ms; using {}", primary_name,
                 now - last_primary, secondary_name);
      }
      out = sink;
    }
    if (out)
      out(f);
  }
};

class FallbackSource final : public LocationSource {
 public:
  FallbackSource(std::unique_ptr<LocationSource> primary,
                 std::unique_ptr<LocationSource> secondary,
                 std::int64_t silence_ms,
                 MonotonicMs clock)
      : primary_(std::move(primary)),
        secondary_(std::move(secondary)),
        silence_ms_(silence_ms),
        clock_(clock ? std::move(clock) : MonotonicMs(&monotonic_ms)) {}
  ~FallbackSource() override { stop(); }

  const char* name() const override { return "auto"; }

  // Satellites come from whichever source knows them (gpsd), even while the
  // other's fixes are used: a receiver sees satellites before it has a fix.
  void set_satellite_sink(SatelliteSink sink) override {
    primary_->set_satellite_sink(sink);
    secondary_->set_satellite_sink(std::move(sink));
  }
  void set_nmea_sink(NmeaSink sink) override {
    primary_->set_nmea_sink(sink);
    secondary_->set_nmea_sink(std::move(sink));
  }
  void set_nmea_wanted(bool wanted) override {
    primary_->set_nmea_wanted(wanted);
    secondary_->set_nmea_wanted(wanted);
  }

  bool start(LocationSink sink) override {
    auto s = std::make_shared<Shared>();
    s->sink = std::move(sink);
    s->clock = clock_;
    s->silence_ms = silence_ms_;
    s->primary_name = primary_->name();
    s->secondary_name = secondary_->name();
    shared_ = s;
    // Each source's sink holds the shared state, which outlives this source
    // if a delivery is under way when it goes.
    const bool p =
        primary_->start([s](const LocationFix& f) { s->from_primary(f); });
    const bool q =
        secondary_->start([s](const LocationFix& f) { s->from_secondary(f); });
    log::i(kTag, "auto: {} first ({}), {} when it has no fix for {} ms ({})",
           primary_->name(), p ? "started" : "not started", secondary_->name(),
           silence_ms_, q ? "started" : "not started");
    return p || q;
  }

  void stop() override {
    if (shared_ == nullptr)
      return;
    {
      // A fix on its way in after this is not delivered.
      const std::lock_guard<std::mutex> lk(shared_->m);
      shared_->sink = nullptr;
    }
    primary_->stop();
    secondary_->stop();
    shared_.reset();
  }

 private:
  std::unique_ptr<LocationSource> primary_, secondary_;
  std::int64_t silence_ms_;
  MonotonicMs clock_;
  std::shared_ptr<Shared> shared_;
};

}  // namespace

std::unique_ptr<LocationSource> make_fallback_source(
    std::unique_ptr<LocationSource> primary,
    std::unique_ptr<LocationSource> secondary,
    std::int64_t silence_ms,
    MonotonicMs clock) {
  return std::make_unique<FallbackSource>(
      std::move(primary), std::move(secondary), silence_ms, std::move(clock));
}

}  // namespace acl::svc::location
