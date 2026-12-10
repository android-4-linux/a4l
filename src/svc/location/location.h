// SPDX-License-Identifier: Apache-2.0
// Provenance: Android SDK android.location.LocationManager / Location public
// surface (AOSP android.jar stubs, Apache-2.0); host mapping from the
// freedesktop GeoClue2 D-Bus API (org.freedesktop.GeoClue2, docs at
// www.freedesktop.org/software/geoclue); sdbus-cpp usage pattern after
// jwinarske/sdbus-cpp-examples (Apache-2.0). No GPL-3.0 sources.
//
// a4l's location hub: the native underside of android.location.LocationManager.
// A pluggable LocationSource seam (host GeoClue2, or a synthetic fixed point)
// feeds the one LocationManager shim above without it caring which. Unlike
// svc/sensor (a poll thread), location is push-driven — the source delivers a
// fix whenever the platform reports one (the GeoClue2 async D-Bus loop).

#ifndef ACL_SVC_LOCATION_LOCATION_H
#define ACL_SVC_LOCATION_LOCATION_H

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string_view>
#include <vector>

namespace acl::svc::location {

// One position report (android.location.Location). Optional fields
// (altitude/speed/bearing) are gated by their has_* flags — GeoClue leaves them
// unset when the source can't determine them, and Android's
// Location.hasAltitude()/hasSpeed()/hasBearing() must then read false.
struct LocationFix {
  double latitude = 0.0;     // degrees
  double longitude = 0.0;    // degrees
  double accuracy_m = 0.0;   // horizontal accuracy radius, meters (>= 0)
  double altitude_m = 0.0;   // meters above the WGS84 ellipsoid
  double speed_mps = 0.0;    // ground speed, meters/second
  double bearing_deg = 0.0;  // direction of travel, degrees [0,360)
  std::int64_t timestamp_ms =
      0;  // UTC time of the fix, unix epoch milliseconds
  bool has_altitude = false;
  bool has_speed = false;
  bool has_bearing = false;
};

using LocationSink = std::function<void(const LocationFix&)>;

// One satellite in view, as android.location.GnssStatus describes it.
struct Satellite {
  int constellation = 0;  // GnssStatus.CONSTELLATION_*: 1 GPS, 2 SBAS,
                          // 3 GLONASS, 4 QZSS, 5 BeiDou, 6 Galileo, 7 NavIC
  int svid = 0;           // in the numbering GnssStatus uses for it
  float cn0_dbhz = 0.0F;  // signal strength; 0 when it is not tracked
  float elevation_deg = 0.0F;
  float azimuth_deg = 0.0F;
  bool used = false;  // in the receiver's last fix
  // The signal's carrier, for a receiver that reports more than one band per
  // satellite (L1 and L2, say): GnssStatus lists each signal as an entry of
  // its own, told apart by this. 0 when it is not known.
  float carrier_hz = 0.0F;
};
using SatelliteSink = std::function<void(const std::vector<Satellite>&)>;
// One NMEA 0183 sentence from the receiver, "$" to the checksum, with no line
// end (android.location.OnNmeaMessageListener's message).
using NmeaSink = std::function<void(std::string_view)>;

// A backend that produces position fixes. start() begins asynchronous delivery
// (the sink is called on the backend's own thread); stop() ends it. A new
// platform backend is a new subclass — nothing above the hub changes.
class LocationSource {
 public:
  virtual ~LocationSource() = default;
  virtual const char* name() const = 0;
  virtual bool start(LocationSink sink) = 0;
  virtual void stop() = 0;
  // Where the satellites in view go, for a source that knows them (gpsd, and
  // a replay of gpsd's reports). Set before start(); others ignore it.
  virtual void set_satellite_sink(SatelliteSink) {}
  // Where the receiver's NMEA sentences go, likewise (gpsd, and a replay of a
  // capture that has them).
  virtual void set_nmea_sink(NmeaSink) {}
  // Whether an app listens for NMEA. A source that has to ask for the
  // sentences (gpsd) asks only while one does. Any time, from any thread.
  virtual void set_nmea_wanted(bool) {}
};

// Pick the source: an ACL_LOCATION_LATLON override (synthetic, for tests)
// wins; then what ACL_LOCATION names: "auto" (the default: gpsd, and the host
// GeoClue2 after 5 s with no gpsd fix), "gpsd" (a receiver behind gpsd at
// ACL_GPSD, default localhost:2947), "geoclue", "file:<capture>[?flags]" (a
// recorded gpsd stream played back; see replay_source.h) or "none". GeoClue2
// is there only when sdbus-c++ is compiled in. Never returns null.
std::unique_ptr<LocationSource> make_location_source();

// Process-wide owner of the source and the last known fix, behind
// android.location.LocationManager.
class LocationHub {
 public:
  static LocationHub& instance();

  // Begin updates (idempotent). Returns true if a real source is delivering.
  // Safe to call from the app thread when the first LocationListener registers.
  bool start();
  void stop();

  // The native → Java delivery callback (set once by location_jni). Invoked on
  // the source thread.
  void set_listener(LocationSink listener);
  void set_satellite_listener(SatelliteSink listener);
  void set_nmea_listener(NmeaSink listener);
  // Whether an app listens for NMEA; passed on to the source, now and at each
  // start().
  void set_nmea_wanted(bool wanted);

  // Most recent fix, if any (for getLastKnownLocation). Returns false when none
  // seen yet.
  bool last(LocationFix* out) const;

  // Whether a real (non-null) source backs this hub — drives
  // LocationManager.isProviderEnabled() and isLocationEnabled(). The answer
  // does not wait for start().
  bool available() const;

  const char* source_name() const;

 private:
  LocationHub() = default;
  void on_fix(const LocationFix& f);
  void on_satellites(const std::vector<Satellite>& s);
  void on_nmea(std::string_view sentence);

  // Held through start() and stop(), never by the delivery callbacks, so a
  // source is started and stopped one at a time without holding m_.
  std::mutex life_;
  mutable std::mutex m_;
  // Made by the first of available() and start() to need it.
  mutable std::unique_ptr<LocationSource> source_;
  bool source_used_ = false;  // start() has been called on source_
  LocationSink listener_;
  SatelliteSink satellite_listener_;
  NmeaSink nmea_listener_;
  bool nmea_wanted_ = false;
  LocationFix last_;
  bool have_last_ = false;
  bool started_ = false;
};

}  // namespace acl::svc::location

#endif  // ACL_SVC_LOCATION_LOCATION_H
