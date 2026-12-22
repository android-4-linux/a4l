// SPDX-License-Identifier: Apache-2.0
// Provenance: original; the org.freedesktop.ModemManager1.Modem.Location
// D-Bus interface (GetLocation, and MMModemLocationSource's GPS_NMEA value)
// from ModemManager's published interface reference; sdbus-c++ usage after
// location.cpp. No GPL-3.0 sources.
#include "svc/location/modem_gnss.h"

#include <sdbus-c++/sdbus-c++.h>

#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "log/log.h"
#include "svc/location/nmea_sky.h"

namespace acl::svc::location {

namespace {

constexpr const char* kTag = "acl.svc.location";
constexpr const char* kMm = "org.freedesktop.ModemManager1";
constexpr const char* kMmPath = "/org/freedesktop/ModemManager1";
constexpr const char* kLocation =
    "org.freedesktop.ModemManager1.Modem.Location";
constexpr std::uint32_t kSourceGpsNmea =
    4;  // MM_MODEM_LOCATION_SOURCE_GPS_NMEA

constexpr std::chrono::seconds kCallTimeout{2};
constexpr std::chrono::seconds kPoll{1};  // a receiver's own rate
// With no ModemManager, no modem, or a receiver that is off: look again
// this often. A call a second would be waste on a host with none of them.
constexpr std::chrono::seconds kIdlePoll{10};
constexpr std::int64_t kHdopFreshMs = 5000;
constexpr std::size_t kMaxText = 16384;  // a snapshot is some 1 kB

std::int64_t steady_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

using Interfaces = std::map<std::string, std::map<std::string, sdbus::Variant>>;

// The first modem that has a Location interface, or an empty path. Asks the
// bus first whether ModemManager is there, so that the call does not start
// it on a host that keeps it for activation.
sdbus::ObjectPath find_modem(sdbus::IConnection& conn) {
  auto bus =
      sdbus::createProxy(conn, sdbus::ServiceName{"org.freedesktop.DBus"},
                         sdbus::ObjectPath{"/org/freedesktop/DBus"});
  bool owned = false;
  bus->callMethod("NameHasOwner")
      .onInterface(sdbus::InterfaceName{"org.freedesktop.DBus"})
      .withArguments(std::string{kMm})
      .storeResultsTo(owned);
  if (!owned)
    return {};
  auto mm = sdbus::createProxy(conn, sdbus::ServiceName{kMm},
                               sdbus::ObjectPath{kMmPath});
  std::map<sdbus::ObjectPath, Interfaces> objects;
  mm->callMethod("GetManagedObjects")
      .onInterface(sdbus::InterfaceName{"org.freedesktop.DBus.ObjectManager"})
      .storeResultsTo(objects);
  for (const auto& [path, ifaces] : objects) {
    if (ifaces.find(kLocation) != ifaces.end())
      return path;
  }
  return {};
}

}  // namespace

void ModemGnss::start(SatelliteSink satellites, NmeaSink nmea) {
  if (thread_.joinable())
    return;
  satellites_ = std::move(satellites);
  nmea_ = std::move(nmea);
  {
    const std::lock_guard<std::mutex> lk(m_);
    stopping_ = false;
  }
  thread_ = std::thread([this] { run(); });
}

void ModemGnss::stop() {
  {
    const std::lock_guard<std::mutex> lk(m_);
    stopping_ = true;
  }
  wake_.notify_all();
  if (thread_.joinable())
    thread_.join();
  hdop_at_ms_ = 0;
}

bool ModemGnss::fix_hdop(float* out) const {
  const std::int64_t at = hdop_at_ms_.load();
  if (at == 0 || steady_ms() - at > kHdopFreshMs)
    return false;
  *out = hdop_.load();
  return true;
}

void ModemGnss::run() {
  std::unique_ptr<sdbus::IConnection> conn;
  std::unique_ptr<sdbus::IProxy> modem;
  std::string last;
  bool told = false;  // the receiver's sentences were seen once
  bool warned = false;
  for (;;) {
    std::chrono::seconds wait = kIdlePoll;
    try {
      if (!conn) {
        conn = sdbus::createSystemBusConnection();
        conn->setMethodCallTimeout(kCallTimeout);
      }
      if (!modem) {
        const sdbus::ObjectPath path = find_modem(*conn);
        if (!path.empty())
          modem = sdbus::createProxy(*conn, sdbus::ServiceName{kMm}, path);
      }
      if (modem) {
        std::map<std::uint32_t, sdbus::Variant> loc;
        modem->callMethod("GetLocation")
            .onInterface(sdbus::InterfaceName{kLocation})
            .storeResultsTo(loc);
        const auto it = loc.find(kSourceGpsNmea);
        if (it != loc.end() && it->second.containsValueOfType<std::string>()) {
          wait = kPoll;
          std::string text = it->second.get<std::string>();
          if (text.size() <= kMaxText) {
            const std::vector<std::string_view> lines = nmea_split(text);
            const NmeaSky sky = parse_nmea_sky(lines);
            if (sky.fix && sky.hdop > 0.0F) {
              hdop_ = sky.hdop;
              hdop_at_ms_ = steady_ms();
            }
            // ModemManager keeps the last sentence of each kind: the same
            // text again is nothing new.
            if (text != last) {
              if (!told && !lines.empty()) {
                told = true;
                log::i(kTag,
                       "satellite data from the modem's receiver "
                       "(ModemManager)");
              }
              // A set caught part-way through the receiver's writing would
              // make satellites come and go: the next read has them all.
              if (satellites_ && sky.complete && !sky.satellites.empty())
                satellites_(sky.satellites);
              if (nmea_ && nmea_wanted_.load()) {
                for (const std::string_view s : lines)
                  nmea_(s);
              }
              last = std::move(text);
            }
          }
        }
      }
    } catch (const sdbus::Error& e) {
      // The modem went, ModemManager restarted, or this session may not
      // read the location: start over from the bus, at the slow rate.
      if (!warned) {
        warned = true;
        log::i(kTag, "no satellite data from ModemManager ({})", e.getName());
      }
      modem.reset();
      conn.reset();
    }
    std::unique_lock<std::mutex> lk(m_);
    if (wake_.wait_for(lk, wait, [this] { return stopping_; }))
      return;
  }
}

}  // namespace acl::svc::location
