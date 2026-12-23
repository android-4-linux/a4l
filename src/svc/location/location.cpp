// SPDX-License-Identifier: Apache-2.0
// Provenance: freedesktop GeoClue2 D-Bus API (org.freedesktop.GeoClue2
// Manager/Client/Location interfaces, public docs) mapped onto Android
// android.location.Location; sdbus-cpp createProxy/
// callMethod/getProperty/uponSignal idiom after src/svc/net/net_backend.cpp and
// jwinarske/sdbus-cpp-examples (Apache-2.0). No GPL-3.0 sources.

#include "svc/location/location.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "acl_config.h"
#include "log/log.h"
#include "svc/location/fallback_source.h"
#include "svc/location/gpsd_source.h"
#include "svc/location/gpsd_tpv.h"
#include "svc/location/kalman_cv.h"
#include "svc/location/nmea_sky.h"
#include "svc/location/replay_source.h"

#if ACL_HAVE_GEOCLUE
#include <sdbus-c++/sdbus-c++.h>
#endif
#if ACL_HAVE_MODEM_GNSS
#include "svc/location/modem_gnss.h"
#endif

namespace acl::svc::location {
namespace {
constexpr const char* kTag = "acl.svc.location";

// Parse "lat,lon[,accuracyMeters]" (ACL_LOCATION_LATLON). Returns false if
// malformed.
bool parse_latlon(const char* s, LocationFix* out) {
  if (s == nullptr || *s == '\0')
    return false;
  char* end = nullptr;
  const double lat = std::strtod(s, &end);
  if (end == s || *end != ',')
    return false;
  const char* p = end + 1;
  const double lon = std::strtod(p, &end);
  if (end == p)
    return false;
  double acc = 10.0;
  if (*end == ',') {
    const char* q = end + 1;
    double a = std::strtod(q, &end);
    if (end != q)
      acc = a;
  }
  out->latitude = lat;
  out->longitude = lon;
  out->accuracy_m = acc < 0 ? 0 : acc;
  out->timestamp_ms = static_cast<std::int64_t>(::time(nullptr)) * 1000;
  return true;
}

// One fixed point (ACL_LOCATION_LATLON), on start and then each second with the
// time it is then, as a receiver at rest reports it: Play services does not
// pass on a fix that is too old. Deterministic for the probe and Tier A tests,
// and a stand-in where the host has no GeoClue2.
class SyntheticSource final : public LocationSource {
 public:
  explicit SyntheticSource(const LocationFix& fix) : fix_(fix) {}
  ~SyntheticSource() override { stop(); }
  const char* name() const override { return "synthetic"; }
  bool start(LocationSink sink) override {
    if (!sink || run_ != nullptr)
      return true;
    sink(now());
    run_ = std::make_shared<Run>();
    // Not joined: at exit it may be in a call into a VM that has ended.
    std::thread([run = run_, fix = fix_, sink = std::move(sink)]() mutable {
      std::unique_lock<std::mutex> lock(run->m);
      while (!run->cv.wait_for(lock, std::chrono::seconds(1),
                               [&run] { return run->stopped; })) {
        lock.unlock();
        fix.timestamp_ms = unix_ms();
        sink(fix);
        lock.lock();
      }
    }).detach();
    return true;
  }
  void stop() override {
    if (run_ == nullptr)
      return;
    {
      const std::lock_guard<std::mutex> lock(run_->m);
      run_->stopped = true;
    }
    run_->cv.notify_one();
    run_.reset();
  }

 private:
  struct Run {
    std::mutex m;
    std::condition_variable cv;
    bool stopped = false;
  };
  static std::int64_t unix_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
  }
  LocationFix now() const {
    LocationFix fix = fix_;
    fix.timestamp_ms = unix_ms();
    return fix;
  }
  LocationFix fix_;
  std::shared_ptr<Run> run_;
};

// A source that yields nothing — GeoClue2 absent and no override.
// isProviderEnabled() reads false.
class NullSource final : public LocationSource {
 public:
  const char* name() const override { return "none"; }
  bool start(LocationSink) override { return false; }
  void stop() override {}
};

#if ACL_HAVE_GEOCLUE
// GeoClue2 RequestedAccuracyLevel enum
// (org.freedesktop.GeoClue2.AccuracyLevel).
enum : uint32_t { kAccExact = 8 };

constexpr const char* kBus = "org.freedesktop.GeoClue2";
constexpr const char* kMgrPath = "/org/freedesktop/GeoClue2/Manager";
constexpr const char* kMgrIface = "org.freedesktop.GeoClue2.Manager";
constexpr const char* kClientIface = "org.freedesktop.GeoClue2.Client";
constexpr const char* kLocIface = "org.freedesktop.GeoClue2.Location";

// GeoClue leaves Altitude at -DBL_MAX and Speed/Heading at -1 when the source
// can't determine them.
bool alt_known(double v) {
  return v > -1.0e300;
}
bool nonneg_known(double v) {
  return v >= 0.0;
}

// GeoClue2 can hold a call for the whole 25 s D-Bus default: 2.7 keeps
// GetClient waiting while agents are configured and none has registered, as on
// a board with no desktop session. The calls get a shorter timeout, and run on
// a thread of their own, so the app that asked for a location never waits on
// them.
constexpr std::chrono::seconds kCallTimeout{5};

// Host GeoClue2 client. Owns an async connection for the LocationUpdated signal
// and the Location reads made from it.
class GeoClue2Source final : public LocationSource {
 public:
  ~GeoClue2Source() override { stop(); }

  const char* name() const override { return "geoclue2"; }

  void set_satellite_sink(SatelliteSink sink) override {
    satellite_sink_ = std::move(sink);
  }
  void set_nmea_sink(NmeaSink sink) override { nmea_sink_ = std::move(sink); }
#if ACL_HAVE_MODEM_GNSS
  void set_nmea_wanted(bool wanted) override { gnss_.set_nmea_wanted(wanted); }
#endif

  // Sets the client up on its own thread and returns true; the outcome is
  // logged when it is known. stop() waits for that thread.
  bool start(LocationSink sink) override {
    if (setup_.joinable())
      return true;
    sink_ = std::move(sink);
    stopping_ = false;
    setup_ = std::thread([this] { setup(); });
#if ACL_HAVE_MODEM_GNSS
    gnss_.start(satellite_sink_, nmea_sink_);
#endif
    return true;
  }

  void stop() override {
#if ACL_HAVE_MODEM_GNSS
    gnss_.stop();
#endif
    stopping_ = true;
    if (setup_.joinable())
      setup_.join();
    teardown(true);
  }

 private:
  // Stops conn_'s event loop and waits for it first: the loop is where
  // on_location() makes location_, and where fixes go to the hub. Then
  // nothing else runs, and the proxies go before their connection.
  void teardown(bool stop_client) {
    if (conn_)
      conn_->leaveEventLoop();
    try {
      if (stop_client && client_)
        client_->callMethod("Stop").onInterface(
            sdbus::InterfaceName{kClientIface});
    } catch (const sdbus::Error&) {
    }
    location_.reset();
    client_.reset();
    conn_.reset();
  }

  // Runs on setup_. stop() joins it before it touches conn_ or client_.
  void setup() {
    const char* step = "connect";
    try {
      conn_ = sdbus::createSystemBusConnection();
      conn_->setMethodCallTimeout(kCallTimeout);
      auto mgr = sdbus::createProxy(*conn_, sdbus::ServiceName{kBus},
                                    sdbus::ObjectPath{kMgrPath});
      step = "GetClient";
      sdbus::ObjectPath client_path;
      mgr->callMethod("GetClient")
          .onInterface(sdbus::InterfaceName{kMgrIface})
          .storeResultsTo(client_path);
      if (stopping_)
        return;

      const char* did = std::getenv("ACL_GEOCLUE_DESKTOP_ID");
      const std::string desktop_id =
          (did != nullptr && *did != '\0') ? did : "acl";

      step = "client properties";
      client_ =
          sdbus::createProxy(*conn_, sdbus::ServiceName{kBus}, client_path);
      const sdbus::InterfaceName ci{kClientIface};
      client_->setProperty("DesktopId").onInterface(ci).toValue(desktop_id);
      client_->setProperty("RequestedAccuracyLevel")
          .onInterface(ci)
          .toValue(uint32_t{kAccExact});
      client_->setProperty("DistanceThreshold")
          .onInterface(ci)
          .toValue(uint32_t{0});
      client_->setProperty("TimeThreshold")
          .onInterface(ci)
          .toValue(uint32_t{0});
      client_->uponSignal("LocationUpdated")
          .onInterface(ci)
          .call([this](const sdbus::ObjectPath&, const sdbus::ObjectPath& np) {
            on_location(np);
          });

      conn_->enterEventLoopAsync();
      if (stopping_)
        return;
      step = "Start";
      client_->callMethod("Start").onInterface(ci);
      log::i(kTag, "GeoClue2 client started (DesktopId='{}', accuracy=EXACT)",
             desktop_id);
    } catch (const sdbus::Error& e) {
      // A timeout at GetClient: GeoClue is waiting for a location agent.
      // AccessDenied at Start: no agent authorized DesktopId and
      // /etc/geoclue/geoclue.conf does not allow it.
      log::w(kTag,
             "GeoClue2 {} failed ({}: {}); no location updates. Run a GeoClue "
             "agent and allow the DesktopId in /etc/geoclue/geoclue.conf "
             "(docs/pi-location.md)",
             step, e.getName(), e.getMessage());
      teardown(false);
    } catch (const std::exception& e) {
      log::w(kTag, "GeoClue2 {} failed ({}); no location updates", step,
             e.what());
      teardown(false);
    }
  }

  // Read the org.freedesktop.GeoClue2.Location object at `path` and push it up.
  // GeoClue ties the Location's access to the connection that owns the client,
  // so the read MUST use conn_ — but conn_ runs the async loop and we're inside
  // its LocationUpdated callback, where a synchronous call would deadlock. So
  // fetch all properties with a single async Properties.GetAll and deliver in
  // its reply (also on the loop thread). The proxy is kept in a member so it
  // outlives the pending reply.
  void on_location(const sdbus::ObjectPath& path) {
    location_ = sdbus::createProxy(*conn_, sdbus::ServiceName{kBus}, path);
    location_->callMethodAsync("GetAll")
        .onInterface(sdbus::InterfaceName{"org.freedesktop.DBus.Properties"})
        .withArguments(std::string{kLocIface})
        .uponReplyInvoke([this](std::optional<sdbus::Error> err,
                                std::map<std::string, sdbus::Variant> props) {
          if (err) {
            log::w(kTag, "GeoClue2 location read failed ({}: {})",
                   err->getName(), err->getMessage());
            return;
          }
          deliver_props(props);
        });
  }

  void deliver_props(std::map<std::string, sdbus::Variant>& p) {
    auto d = [&p](const char* k) -> double {
      auto it = p.find(k);
      return it != p.end() ? it->second.get<double>() : 0.0;
    };
    LocationFix f{};
    f.latitude = d("Latitude");
    f.longitude = d("Longitude");
    f.accuracy_m = d("Accuracy");
    const double alt = d("Altitude");
    const double spd = d("Speed");
    const double hdg = d("Heading");
    f.has_altitude = alt_known(alt);
    if (f.has_altitude)
      f.altitude_m = alt;
    f.has_speed = nonneg_known(spd);
    if (f.has_speed)
      f.speed_mps = spd;
    f.has_bearing = nonneg_known(hdg);
    if (f.has_bearing)
      f.bearing_deg = hdg;
    std::int64_t secs = 0;
    if (auto it = p.find("Timestamp"); it != p.end()) {
      auto ts = it->second.get<sdbus::Struct<uint64_t, uint64_t>>();
      secs = static_cast<std::int64_t>(ts.get<0>());
    }
    f.timestamp_ms = secs != 0
                         ? secs * 1000
                         : static_cast<std::int64_t>(::time(nullptr)) * 1000;
    if (f.accuracy_m < 0)
      f.accuracy_m = 0;
    // GeoClue2 states a satellite fix's accuracy as 0, 1 or 3 m, by the
    // dilution of precision alone. With the receiver's own figure at hand,
    // never claim better than it supports.
#if ACL_HAVE_MODEM_GNSS
    float hdop = 0.0F;
    if (gnss_.fix_hdop(&hdop) && f.accuracy_m < accuracy_from_hdop(hdop))
      f.accuracy_m = accuracy_from_hdop(hdop);
#endif
    if (sink_)
      sink_(f);
  }

  LocationSink sink_;
  SatelliteSink satellite_sink_;
  NmeaSink nmea_sink_;
#if ACL_HAVE_MODEM_GNSS
  ModemGnss gnss_;  // the satellites and sentences GeoClue2 leaves out
#endif
  std::unique_ptr<sdbus::IConnection>
      conn_;  // async loop: LocationUpdated + async Location reads
  std::unique_ptr<sdbus::IProxy> client_;
  std::unique_ptr<sdbus::IProxy>
      location_;  // current Location proxy (keeps the async read alive)
  std::thread setup_;
  std::atomic<bool> stopping_{false};
};
#endif  // ACL_HAVE_GEOCLUE

}  // namespace

#if ACL_HAVE_LOCATION
namespace {
// The host's GeoClue2, or no source where a4l was built without sdbus-c++.
std::unique_ptr<LocationSource> make_geoclue_source() {
#if ACL_HAVE_GEOCLUE
  return std::make_unique<GeoClue2Source>();
#else
  return std::make_unique<NullSource>();
#endif
}

// gpsd where ACL_GPSD says, localhost:2947 when it is not set.
std::unique_ptr<LocationSource> make_gpsd_from_env(bool asked) {
  const char* at = std::getenv("ACL_GPSD");
  std::string host, port;
  if (!parse_gpsd_endpoint(at != nullptr ? at : "", &host, &port)) {
    log::w(kTag, "ACL_GPSD='{}' is not host[:port]; using localhost:2947",
           std::string(at != nullptr ? at : ""));
    host = "localhost";
    port = "2947";
  }
  log::i(kTag, "location source: gpsd at {}:{}", host, port);
  return make_gpsd_source(std::move(host), std::move(port), asked);
}
}  // namespace

namespace {
// The source ACL_LOCATION_LATLON or ACL_LOCATION names, unfiltered.
std::unique_ptr<LocationSource> make_source_from_env() {
  LocationFix synth{};
  if (parse_latlon(std::getenv("ACL_LOCATION_LATLON"), &synth)) {
    log::i(kTag,
           "location source: synthetic ({},{} +/-{}m) from ACL_LOCATION_LATLON",
           synth.latitude, synth.longitude, synth.accuracy_m);
    return std::make_unique<SyntheticSource>(synth);
  }
  // ACL_LOCATION names the source: "auto" (gpsd, and GeoClue2 while gpsd has
  // no fix), "gpsd" (a GNSS receiver behind gpsd, at ACL_GPSD or
  // localhost:2947), "geoclue", "file:<capture>[?fast,loop]" (a recorded gpsd
  // stream played back) or "none". Not set, it is auto.
  const char* chosen = std::getenv("ACL_LOCATION");
  const std::string_view want = chosen != nullptr ? chosen : "";
  if (want == "gpsd")
    return make_gpsd_from_env(true);
  if (want == "none") {
    log::i(kTag, "location source: none (ACL_LOCATION=none)");
    return std::make_unique<NullSource>();
  }
  if (want == "geoclue") {
    auto g = make_geoclue_source();
    log::i(kTag, "location source: {}",
           std::strcmp(g->name(), "none") == 0 ? "none (built without GeoClue2)"
                                               : "GeoClue2");
    return g;
  }
  if (want.substr(0, 5) == "file:") {
    std::string path;
    ReplayOptions options;
    if (!parse_replay_spec(want.substr(5), &path, &options)) {
      log::w(kTag,
             "ACL_LOCATION='{}' is not file:<path>[?fast,realtime,loop]; no "
             "location source",
             want);
      return std::make_unique<NullSource>();
    }
    auto r = make_replay_source(path, options);
    if (r == nullptr) {
      log::w(kTag, "replay: cannot read {}; no location source", path);
      return std::make_unique<NullSource>();
    }
    log::i(kTag, "location source: replay of {}", path);
    return r;
  }
  if (!want.empty() && want != "auto")
    log::w(kTag,
           "ACL_LOCATION='{}' is not auto, gpsd, geoclue, file:<path> or "
           "none; using auto",
           want);
  // gpsd is tried and not insisted on: a desktop often has gpsd's socket
  // listening with no receiver behind it, and GeoClue2 serves there.
  return make_fallback_source(make_gpsd_from_env(false), make_geoclue_source());
}
}  // namespace
#endif  // ACL_HAVE_LOCATION

std::unique_ptr<LocationSource> make_location_source() {
#if !ACL_HAVE_LOCATION
  // Built with -Dlocation=disabled: only the position set by hand.
  LocationFix synth{};
  if (parse_latlon(std::getenv("ACL_LOCATION_LATLON"), &synth)) {
    log::i(kTag,
           "location source: synthetic ({},{} +/-{}m) from ACL_LOCATION_LATLON",
           synth.latitude, synth.longitude, synth.accuracy_m);
    return std::make_unique<SyntheticSource>(synth);
  }
  log::i(kTag,
         "location source: none (built without location; ACL_LOCATION_LATLON "
         "sets a position)");
  return std::make_unique<NullSource>();
#else
  auto source = make_source_from_env();
  // ACL_LOCATION_FILTER=kalman.cv[?q=<m^2/s^3>] smooths the source's fixes.
  const char* spec = std::getenv("ACL_LOCATION_FILTER");
  if (spec == nullptr || *spec == '\0')
    return source;
  double q = 0.0;
  if (!parse_filter_spec(spec, &q)) {
    log::w(kTag,
           "ACL_LOCATION_FILTER='{}' is not kalman.cv[?q=<value>]; fixes "
           "are not filtered",
           spec);
    return source;
  }
  if (std::strcmp(source->name(), "none") == 0)
    return source;
  log::i(kTag, "location filter: kalman.cv (q={})", q);
  return make_filtered_source(std::move(source), q);
#endif  // ACL_HAVE_LOCATION
}

LocationHub& LocationHub::instance() {
  static LocationHub hub;
  return hub;
}

void LocationHub::set_listener(LocationSink listener) {
  std::lock_guard<std::mutex> lk(m_);
  listener_ = std::move(listener);
}

void LocationHub::set_satellite_listener(SatelliteSink listener) {
  std::lock_guard<std::mutex> lk(m_);
  satellite_listener_ = std::move(listener);
}

void LocationHub::set_nmea_listener(NmeaSink listener) {
  std::lock_guard<std::mutex> lk(m_);
  nmea_listener_ = std::move(listener);
}

void LocationHub::set_nmea_wanted(bool wanted) {
  // life_ keeps start() and stop() from replacing the source meanwhile.
  const std::lock_guard<std::mutex> life(life_);
  LocationSource* src = nullptr;
  {
    std::lock_guard<std::mutex> lk(m_);
    nmea_wanted_ = wanted;
    if (started_)
      src = source_.get();
  }
  if (src != nullptr)
    src->set_nmea_wanted(wanted);
}

bool LocationHub::start() {
  const std::lock_guard<std::mutex> life(life_);
  bool nmea_wanted = false;
  {
    std::lock_guard<std::mutex> lk(m_);
    if (started_)
      return source_ != nullptr &&
             std::strcmp(source_->name(), "none") != 0;  // already up
    started_ = true;
    // A source is started once. The one available() made is still unused;
    // one that was stopped is replaced.
    if (source_ == nullptr || source_used_)
      source_ = make_location_source();
    source_used_ = true;
    nmea_wanted = nmea_wanted_;
  }
  // start() the source outside the lock (it may block on D-Bus / call the sink
  // re-entrantly).
  source_->set_satellite_sink(
      [this](const std::vector<Satellite>& s) { on_satellites(s); });
  source_->set_nmea_sink([this](std::string_view s) { on_nmea(s); });
  source_->set_nmea_wanted(nmea_wanted);
  const bool ok = source_->start([this](const LocationFix& f) { on_fix(f); });
  log::i(kTag, "location hub started (source={}, delivering={})",
         source_->name(), ok);
  return ok;
}

// A source's stop() may wait for its delivery thread (GeoClue2's joins its
// D-Bus loop), and that thread may be waiting for m_ in on_fix(): the source is
// stopped with m_ released. life_ keeps start() from replacing it meanwhile.
void LocationHub::stop() {
  const std::lock_guard<std::mutex> life(life_);
  LocationSource* src = nullptr;
  {
    std::lock_guard<std::mutex> lk(m_);
    started_ = false;
    src = source_.get();
  }
  if (src != nullptr)
    src->stop();
}

void LocationHub::on_fix(const LocationFix& f) {
  LocationSink cb;
  {
    std::lock_guard<std::mutex> lk(m_);
    last_ = f;
    have_last_ = true;
    cb = listener_;
  }
  if (cb)
    cb(f);
}

void LocationHub::on_satellites(const std::vector<Satellite>& s) {
  SatelliteSink cb;
  {
    std::lock_guard<std::mutex> lk(m_);
    if (!started_)
      return;  // the source is stopping
    cb = satellite_listener_;
  }
  if (cb)
    cb(s);
}

void LocationHub::on_nmea(std::string_view sentence) {
  NmeaSink cb;
  {
    std::lock_guard<std::mutex> lk(m_);
    if (!started_)
      return;  // the source is stopping
    cb = nmea_listener_;
  }
  if (cb)
    cb(sentence);
}

bool LocationHub::last(LocationFix* out) const {
  std::lock_guard<std::mutex> lk(m_);
  if (!have_last_ || out == nullptr)
    return false;
  *out = last_;
  return true;
}

bool LocationHub::available() const {
  std::lock_guard<std::mutex> lk(m_);
  // An app asks whether location is on, and which providers are, before it
  // asks for a location, and there was no source until it asked for one: the
  // answer was no, and the app said to turn location on. The source is made
  // here, and not started.
  if (source_ == nullptr)
    source_ = make_location_source();
  // A real source is anything but the NullSource ("none").
  return std::strcmp(source_->name(), "none") != 0;
}

const char* LocationHub::source_name() const {
  std::lock_guard<std::mutex> lk(m_);
  return source_ ? source_->name() : "unstarted";
}

}  // namespace acl::svc::location
