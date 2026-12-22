// SPDX-License-Identifier: Apache-2.0
// Provenance: original test helper; the GeoClue2 D-Bus interface
// (org.freedesktop.GeoClue2 Manager, Client and Location, GeoClue's
// documentation); sdbus-c++ usage after upower_stub_main.cpp. No GPL-3.0
// sources.
//
// A stand-in GeoClue2 for run_location_auto_test.py. It owns
// org.freedesktop.GeoClue2 on the bus named by DBUS_SYSTEM_BUS_ADDRESS.
// Manager.GetClient gives one client; once the client is started it signals
// LocationUpdated every 500 ms, alternating between two Location objects, with
// made-up positions around latitude 10, longitude 20 (a test's way to tell its
// fixes from gpsd's). ACL_GEOCLUE_STUB_INTERVAL_MS sets another interval
// (run_location_hub_stop_test.py signals every 2 ms), and
// ACL_GEOCLUE_STUB_ACCURACY another Accuracy than 25 m.
//
// With ACL_GEOCLUE_STUB_MODEM=1 it also owns org.freedesktop.ModemManager1
// with one modem whose Location.GetLocation gives NMEA sentences the way
// ModemManager does (source 4, the last sentence of each kind): ten GPS and
// two GLONASS satellites, five used, HDOP 1.2, and a time that moves with
// each call (run_location_geoclue_gnss_test.py). The position in them is the
// one of NMEA's own published example.
//
// With --silent it owns the name and answers nothing, the way GeoClue 2.7
// holds Manager.GetClient while it waits for a location agent that never
// registers (run_location_geoclue_timeout_test.py).
#include <sdbus-c++/sdbus-c++.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <string>
#include <thread>

namespace {
// "$" + body + "*" + NMEA's checksum + CR LF.
std::string sentence(const std::string& body) {
  unsigned sum = 0;
  for (const char c : body) {
    sum ^= static_cast<unsigned char>(c);
  }
  char tail[8];
  std::snprintf(tail, sizeof(tail), "*%02X\r\n", sum);
  return "$" + body + tail;
}

std::string nmea_snapshot(int tick) {
  char time[16];
  std::snprintf(time, sizeof(time), "1235%02d.00", tick % 60);
  std::string out;
  out += sentence("GPGSA,A,3,04,05,07,09,,,,,,,,,2.5,1.2,2.1,1");
  out += sentence("GNGSA,A,3,66,,,,,,,,,,,,2.5,1.2,2.1,2");
  out += sentence(std::string{"GPRMC,"} + time +
                  ",A,4807.038,N,01131.000,E,0.5,84.4,221226,,,A,V");
  out += sentence(
      "GPGSV,3,1,10,04,26,133,31,05,17,319,28,07,75,296,44,08,27,"
      "113,,1");
  out += sentence(
      "GPGSV,3,2,10,09,60,149,40,14,14,212,,16,21,047,,21,33,289,"
      ",1");
  out += sentence("GPGSV,3,3,10,27,26,071,,30,42,271,,1");
  out += sentence("GLGSV,1,1,02,66,80,274,35,76,78,247,,1");
  out += sentence(std::string{"GPGGA,"} + time +
                  ",4807.038,N,01131.000,E,1,05,1.2,545.4,M,46.9,M,,");
  out += "$GPGSV,1,1,01,31,10,010,20,1*00\r\n";  // a wrong checksum: left out
  return out;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && std::strcmp(argv[1], "--silent") == 0) {
    auto conn = sdbus::createSystemBusConnection(
        sdbus::ServiceName{"org.freedesktop.GeoClue2"});
    std::printf("STUB: ready\n");
    std::fflush(stdout);
    for (;;) {
      ::pause();
    }
  }
  const sdbus::InterfaceName client_iface{"org.freedesktop.GeoClue2.Client"};
  const sdbus::InterfaceName loc_iface{"org.freedesktop.GeoClue2.Location"};
  const sdbus::ObjectPath client_path{"/org/freedesktop/GeoClue2/Client/1"};
  const sdbus::ObjectPath loc_path[2] = {
      sdbus::ObjectPath{"/org/freedesktop/GeoClue2/Location/1"},
      sdbus::ObjectPath{"/org/freedesktop/GeoClue2/Location/2"}};

  std::atomic<int> n{0};
  std::atomic<bool> started{false};
  std::string desktop_id;
  std::uint32_t accuracy = 0;
  std::uint32_t distance = 0;
  std::uint32_t time_threshold = 0;

  auto conn = sdbus::createSystemBusConnection(
      sdbus::ServiceName{"org.freedesktop.GeoClue2"});
  auto mgr = sdbus::createObject(
      *conn, sdbus::ObjectPath{"/org/freedesktop/GeoClue2/Manager"});
  mgr->addVTable(
         sdbus::registerMethod("GetClient").implementedAs([client_path] {
           return client_path;
         }))
      .forInterface(sdbus::InterfaceName{"org.freedesktop.GeoClue2.Manager"});

  auto client = sdbus::createObject(*conn, client_path);
  client
      ->addVTable(sdbus::registerMethod("Start").implementedAs(
                      [&started] { started = true; }),
                  sdbus::registerMethod("Stop").implementedAs(
                      [&started] { started = false; }),
                  sdbus::registerSignal("LocationUpdated")
                      .withParameters<sdbus::ObjectPath, sdbus::ObjectPath>(),
                  sdbus::registerProperty("DesktopId")
                      .withGetter([&desktop_id] { return desktop_id; })
                      .withSetter([&desktop_id](const std::string& v) {
                        desktop_id = v;
                      }),
                  sdbus::registerProperty("RequestedAccuracyLevel")
                      .withGetter([&accuracy] { return accuracy; })
                      .withSetter([&accuracy](const std::uint32_t& v) {
                        accuracy = v;
                      }),
                  sdbus::registerProperty("DistanceThreshold")
                      .withGetter([&distance] { return distance; })
                      .withSetter([&distance](const std::uint32_t& v) {
                        distance = v;
                      }),
                  sdbus::registerProperty("TimeThreshold")
                      .withGetter([&time_threshold] { return time_threshold; })
                      .withSetter([&time_threshold](const std::uint32_t& v) {
                        time_threshold = v;
                      }))
      .forInterface(client_iface);

  std::unique_ptr<sdbus::IObject> loc[2];
  for (int i = 0; i < 2; ++i) {
    loc[i] = sdbus::createObject(*conn, loc_path[i]);
    loc[i]
        ->addVTable(
            sdbus::registerProperty("Latitude").withGetter([&n] {
              return 10.0 + n.load() * 1e-5;
            }),
            sdbus::registerProperty("Longitude").withGetter([] {
              return 20.0;
            }),
            sdbus::registerProperty("Accuracy").withGetter([] {
              const char* v = std::getenv("ACL_GEOCLUE_STUB_ACCURACY");
              return v != nullptr ? std::atof(v) : 25.0;
            }),
            sdbus::registerProperty("Altitude").withGetter([] {
              return -1.7976931348623157e308;
            }),
            sdbus::registerProperty("Speed").withGetter([] { return -1.0; }),
            sdbus::registerProperty("Heading").withGetter([] { return -1.0; }),
            sdbus::registerProperty("Timestamp").withGetter([] {
              return sdbus::Struct<std::uint64_t, std::uint64_t>{
                  static_cast<std::uint64_t>(std::time(nullptr)),
                  std::uint64_t{0}};
            }))
        .forInterface(loc_iface);
  }

  std::unique_ptr<sdbus::IObject> mm;
  std::unique_ptr<sdbus::IObject> modem;
  std::atomic<int> polls{0};
  if (const char* v = std::getenv("ACL_GEOCLUE_STUB_MODEM");
      v != nullptr && std::strcmp(v, "1") == 0) {
    const sdbus::ObjectPath modem_path{
        "/org/freedesktop/ModemManager1/Modem/0"};
    const std::string loc_name = "org.freedesktop.ModemManager1.Modem.Location";
    conn->requestName(sdbus::ServiceName{"org.freedesktop.ModemManager1"});
    mm = sdbus::createObject(
        *conn, sdbus::ObjectPath{"/org/freedesktop/ModemManager1"});
    // sd-bus answers GetManagedObjects itself, from the objects below here.
    mm->addObjectManager();
    modem = sdbus::createObject(*conn, modem_path);
    modem
        ->addVTable(
            sdbus::registerMethod("GetLocation").implementedAs([&polls] {
              std::map<std::uint32_t, sdbus::Variant> r;
              r[4] = sdbus::Variant{nmea_snapshot(++polls)};
              return r;
            }))
        .forInterface(sdbus::InterfaceName{loc_name});
  }

  int interval_ms = 500;
  if (const char* v = std::getenv("ACL_GEOCLUE_STUB_INTERVAL_MS");
      v != nullptr && std::atoi(v) > 0) {
    interval_ms = std::atoi(v);
  }
  std::thread ticker([&] {
    for (;;) {
      std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms));
      if (!started) {
        continue;
      }
      const int i = ++n;
      client->emitSignal("LocationUpdated")
          .onInterface(client_iface)
          .withArguments(loc_path[(i + 1) % 2], loc_path[i % 2]);
    }
  });
  ticker.detach();

  std::printf("STUB: ready\n");
  std::fflush(stdout);
  conn->enterEventLoop();
  return 0;
}
