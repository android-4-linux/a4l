// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test code; report lines in the form gpsd_json(5)
// documents, with made-up positions. No GPL-3.0 sources.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

#include "svc/location/gpsd_tpv.h"

using acl::svc::location::fix_from_gpsd_line;
using acl::svc::location::kMaxNmea;
using acl::svc::location::LocationFix;
using acl::svc::location::nmea_from_gpsd_line;
using acl::svc::location::parse_gpsd_endpoint;
using acl::svc::location::Satellite;
using acl::svc::location::satellites_from_gpsd_line;
using acl::svc::location::SkyReports;
using Catch::Approx;

TEST_CASE("a gpsd TPV report with a 3D fix is a location", "[location][gpsd]") {
  const std::string line =
      R"({"class":"TPV","device":"/dev/ttyACM0","mode":3,)"
      R"("time":"2026-11-27T20:50:41.250Z","ept":0.005,"lat":48.117300,)"
      R"("lon":11.516670,"altHAE":545.4,"altMSL":499.6,"alt":499.6,)"
      R"("epx":4.2,"epy":6.1,"epv":9.0,"track":84.4,"magtrack":80.9,)"
      R"("speed":11.52,"climb":0.0,"eps":0.3,"eph":7.5,"sep":12.0})"
      "\r";
  LocationFix f{};
  int mode = -1;
  REQUIRE(fix_from_gpsd_line(line, &f, &mode));
  CHECK(mode == 3);
  CHECK(f.latitude == Approx(48.1173));
  CHECK(f.longitude == Approx(11.51667));
  CHECK(f.accuracy_m == Approx(7.5));
  CHECK(f.has_altitude);
  CHECK(f.altitude_m == Approx(545.4));  // above the ellipsoid, not sea level
  CHECK(f.has_speed);
  CHECK(f.speed_mps == Approx(11.52));
  CHECK(f.has_bearing);
  CHECK(f.bearing_deg == Approx(84.4));
  // 2026-11-27T20:50:41.250Z
  CHECK(f.timestamp_ms == 1795812641250LL);
}

TEST_CASE("a 2D fix has a position and no height", "[location][gpsd]") {
  const std::string line =
      R"({"class":"TPV","mode":2,"time":"2026-11-27T20:50:42.000Z",)"
      R"("lat":-33.8568,"lon":151.2153,"altHAE":30.0,"epx":12.0,"epy":9.0})";
  LocationFix f{};
  int mode = -1;
  REQUIRE(fix_from_gpsd_line(line, &f, &mode));
  CHECK(mode == 2);
  CHECK(f.latitude == Approx(-33.8568));
  CHECK(f.longitude == Approx(151.2153));
  CHECK(f.accuracy_m == Approx(12.0));  // no eph: the larger of epx and epy
  CHECK_FALSE(f.has_altitude);
  CHECK_FALSE(f.has_speed);
  CHECK_FALSE(f.has_bearing);
  CHECK(f.timestamp_ms == 1795812642000LL);
}

TEST_CASE("what is not a fix is not a location", "[location][gpsd]") {
  LocationFix f{};
  int mode = 99;
  // The receiver has not found itself yet: a TPV, and no position.
  CHECK_FALSE(fix_from_gpsd_line(
      R"({"class":"TPV","device":"/dev/ttyACM0","mode":1,"time":"2026-11-27T20:50:40.000Z"})",
      &f, &mode));
  CHECK(mode == 1);
  CHECK_FALSE(fix_from_gpsd_line(R"({"class":"TPV","mode":0})", &f, &mode));
  CHECK(mode == 0);
  // A fix mode and no coordinates, or coordinates that are not on the globe.
  CHECK_FALSE(
      fix_from_gpsd_line(R"({"class":"TPV","mode":3,"lat":1.0})", &f, &mode));
  CHECK_FALSE(fix_from_gpsd_line(
      R"({"class":"TPV","mode":3,"lat":91.0,"lon":0.0})", &f, &mode));
  CHECK_FALSE(fix_from_gpsd_line(
      R"({"class":"TPV","mode":3,"lat":0.0,"lon":-181.0})", &f, &mode));
  // gpsd's other lines.
  CHECK_FALSE(fix_from_gpsd_line(
      R"({"class":"VERSION","release":"3.25","rev":"3.25","proto_major":3,"proto_minor":15})",
      &f, &mode));
  CHECK(mode == -1);
  CHECK_FALSE(fix_from_gpsd_line(
      R"({"class":"SKY","device":"/dev/ttyACM0","hdop":1.2,"satellites":[)"
      R"({"PRN":5,"el":31.0,"az":86.0,"ss":41.0,"used":true},)"
      R"({"PRN":13,"el":12.0,"az":310.0,"ss":20.0,"used":false}]})",
      &f, &mode));
  CHECK_FALSE(fix_from_gpsd_line(
      R"({"class":"DEVICES","devices":[{"class":"DEVICE","path":"/dev/ttyACM0","driver":"u-blox","activated":"2026-11-27T20:50:00.000Z"}]})",
      &f, &mode));
  CHECK_FALSE(fix_from_gpsd_line(
      R"({"class":"WATCH","enable":true,"json":true,"nmea":false,"raw":0,"scaled":false,"timing":false,"split24":false,"pps":false})",
      &f, &mode));
}

TEST_CASE("a position after a nested member is still found",
          "[location][gpsd]") {
  LocationFix f{};
  REQUIRE(fix_from_gpsd_line(
      R"({"extra":{"lat":1.0,"deep":[1,[2,{"lon":3.0}],"x\"y"]},"class":"TPV",)"
      R"("mode":3,"lat":10.5,"lon":20.25,"note":"a é b","flag":null})",
      &f));
  CHECK(f.latitude == Approx(10.5));  // the top level's, not the nested one
  CHECK(f.longitude == Approx(20.25));
}

TEST_CASE("a line that is not a JSON object is refused", "[location][gpsd]") {
  LocationFix f{};
  const char* bad[] = {
      "",
      "garbage",
      "[1,2,3]",
      R"({"class":"TPV","mode":3,"lat":1.0,"lon":2.0)",        // not closed
      R"({"class":"TPV","mode":3,"lat":1.0,"lon":2.0} tail)",  // more after it
      R"({"class":"TPV","mode":3,"lat":1.0,"lon":})",          // no value
      R"({"class":"TPV","mode":3,"lat":1e999,"lon":2.0})",     // not finite
      R"({"class":"TPV","mode":3,"lat":"1.0","lon":2.0})",     // a string
      R"({"class":"TPV" "mode":3})",                           // no comma
      R"({"class":"TPV","mode":3,"lat":1.0,"lon":2.0,"s":"unterminated})",
      R"({class:"TPV"})",
  };
  for (const char* line : bad) {
    INFO(line);
    CHECK_FALSE(fix_from_gpsd_line(line, &f));
  }
  // Nesting deeper than gpsd's is refused, not followed.
  std::string deep = R"({"class":"TPV","mode":3,"lat":1.0,"lon":2.0,"d":)";
  deep += std::string(40, '[') + std::string(40, ']') + "}";
  CHECK_FALSE(fix_from_gpsd_line(deep, &f));
  // A time that cannot be read is the time now, not a refusal.
  REQUIRE(fix_from_gpsd_line(
      R"({"class":"TPV","mode":3,"lat":1.0,"lon":2.0,"time":"yesterday"})",
      &f));
  CHECK(f.timestamp_ms > 1700000000000LL);
}

TEST_CASE("ACL_GPSD names a host, a port, or both", "[location][gpsd]") {
  std::string host, port;
  REQUIRE(parse_gpsd_endpoint("", &host, &port));
  CHECK(host == "localhost");
  CHECK(port == "2947");
  REQUIRE(parse_gpsd_endpoint("gps.local", &host, &port));
  CHECK(host == "gps.local");
  CHECK(port == "2947");
  REQUIRE(parse_gpsd_endpoint("127.0.0.1:12345", &host, &port));
  CHECK(host == "127.0.0.1");
  CHECK(port == "12345");
  REQUIRE(parse_gpsd_endpoint(":3000", &host, &port));
  CHECK(host == "localhost");
  CHECK(port == "3000");
  REQUIRE(parse_gpsd_endpoint("[::1]:2948", &host, &port));
  CHECK(host == "::1");
  CHECK(port == "2948");
  REQUIRE(parse_gpsd_endpoint("[fe80::1]", &host, &port));
  CHECK(host == "fe80::1");
  CHECK(port == "2947");
  CHECK_FALSE(parse_gpsd_endpoint("::1", &host, &port));  // which colon?
  CHECK_FALSE(parse_gpsd_endpoint("host:port", &host, &port));
  CHECK_FALSE(parse_gpsd_endpoint("host:70000", &host, &port));
  CHECK_FALSE(parse_gpsd_endpoint("[::1", &host, &port));
  CHECK_FALSE(parse_gpsd_endpoint("[::1]x", &host, &port));
  CHECK_FALSE(parse_gpsd_endpoint("a b", &host, &port));
  CHECK_FALSE(parse_gpsd_endpoint("/run/gpsd.sock", &host, &port));
}

TEST_CASE("a gpsd SKY report lists the satellites in GnssStatus terms",
          "[location][gpsd]") {
  // Made-up sky: GPS 5 used, Galileo 12, QZSS 3, GLONASS slot 7 not tracked,
  // an IMES transmitter (no GnssStatus system) and SBAS 131.
  const std::string line =
      R"({"class":"SKY","device":"/dev/ttyACM0","nSat":6,"uSat":1,"satellites":[)"
      R"({"PRN":5,"gnssid":0,"svid":5,"el":42.0,"az":120.0,"ss":38.0,"used":true},)"
      R"({"PRN":312,"gnssid":2,"svid":12,"el":15.0,"az":360.0,"ss":30.0,"used":false},)"
      R"({"PRN":195,"gnssid":5,"svid":3,"el":70.0,"az":200.0,"ss":41.0,"used":false},)"
      R"({"PRN":71,"gnssid":6,"svid":7,"el":-91,"az":0,"ss":0,"used":false},)"
      R"({"PRN":173,"gnssid":4,"svid":1,"ss":20.0,"used":false},)"
      R"({"PRN":131,"gnssid":1,"svid":131,"el":30.0,"az":180.0,"ss":35.5,"used":false,"health":1}]})"
      "\r";
  std::vector<Satellite> s;
  REQUIRE(satellites_from_gpsd_line(line, &s));
  REQUIRE(s.size() == 5);
  CHECK(s[0].constellation == 1);
  CHECK(s[0].svid == 5);
  CHECK(s[0].used);
  CHECK(s[0].cn0_dbhz == Approx(38.0));
  CHECK(s[0].elevation_deg == Approx(42.0));
  CHECK(s[0].azimuth_deg == Approx(120.0));
  CHECK(s[1].constellation == 6);
  CHECK(s[1].svid == 12);
  CHECK(s[1].azimuth_deg == Approx(0.0));  // 360 is north
  CHECK_FALSE(s[1].used);
  CHECK(s[2].constellation == 4);
  CHECK(s[2].svid == 195);  // QZSS 3 is 195 in GnssStatus
  CHECK(s[3].constellation == 3);
  CHECK(s[3].svid == 7);
  CHECK(s[3].cn0_dbhz == Approx(0.0));       // not tracked
  CHECK(s[3].elevation_deg == Approx(0.0));  // -91: gpsd does not know
  CHECK(s[4].constellation == 2);
  CHECK(s[4].svid == 131);
}

TEST_CASE("an older gpsd's SKY report places satellites by PRN",
          "[location][gpsd]") {
  const std::string line =
      R"({"class":"SKY","satellites":[{"PRN":7,"el":10,"az":20,"ss":25,"used":true},)"
      R"({"PRN":70,"ss":20,"used":false},{"PRN":210,"ss":22,"used":false},)"
      R"({"PRN":305,"ss":28,"used":false},{"PRN":99,"ss":28,"used":false}]})";
  std::vector<Satellite> s;
  REQUIRE(satellites_from_gpsd_line(line, &s));
  REQUIRE(s.size() == 4);  // PRN 99 has no system
  CHECK((s[0].constellation == 1 && s[0].svid == 7 && s[0].used));
  CHECK((s[1].constellation == 3 && s[1].svid == 6));
  CHECK((s[2].constellation == 5 && s[2].svid == 10));
  CHECK((s[3].constellation == 6 && s[3].svid == 5));
}

TEST_CASE("a report that lists no satellites leaves them as they were",
          "[location][gpsd]") {
  std::vector<Satellite> s(1);
  // gpsd sends SKY reports with counts only between full ones.
  CHECK_FALSE(satellites_from_gpsd_line(
      R"({"class":"SKY","device":"/dev/ttyACM0","nSat":9,"uSat":7})", &s));
  CHECK_FALSE(satellites_from_gpsd_line(
      R"({"class":"TPV","mode":3,"lat":1.0,"lon":2.0})", &s));
  CHECK_FALSE(satellites_from_gpsd_line(
      R"({"class":"SKY","satellites":[{"PRN":5,"used":maybe}]})", &s));
  CHECK_FALSE(
      satellites_from_gpsd_line(R"({"class":"SKY","satellites":[)", &s));
  CHECK(s.size() == 1);
  // An empty sky is a sky.
  REQUIRE(satellites_from_gpsd_line(R"({"class":"SKY","satellites":[]})", &s));
  CHECK(s.empty());
}

TEST_CASE("an NMEA sentence from gpsd loses its line end and nothing else",
          "[location][gpsd]") {
  const std::string line =
      "$GPRMC,120000.00,A,1000.000,N,02000.000,E,0.0,0.0,091226,,,A*6B\r\n";
  std::string_view s;
  REQUIRE(nmea_from_gpsd_line(line, &s));
  CHECK(s == "$GPRMC,120000.00,A,1000.000,N,02000.000,E,0.0,0.0,091226,,,A*6B");
  CHECK(s.data() == line.data());  // a view of the line, not a copy
  REQUIRE(nmea_from_gpsd_line("$GNGSA,A,3,,,,,,,,,,,,,2.0,1.0,1.7*2D", &s));
  CHECK(s.size() == 37);
}

TEST_CASE("only printable \"$\" sentences of a sane length are NMEA",
          "[location][gpsd]") {
  std::string_view s = "unchanged";
  CHECK_FALSE(nmea_from_gpsd_line(R"({"class":"TPV","mode":1})", &s));
  CHECK_FALSE(
      nmea_from_gpsd_line("!AIVDM,1,1,,A,13aEOK?P00PD2wVMdLDRhgvL289?,0*26",
                          &s));  // AIS, not a receiver's
  CHECK_FALSE(
      nmea_from_gpsd_line("$GPTXT,01,01,02,\x01"
                          "bad*00",
                          &s));
  CHECK_FALSE(nmea_from_gpsd_line("$GPTXT,01,01,02,caf\xc3\xa9*00", &s));
  CHECK_FALSE(nmea_from_gpsd_line("$GP\r\n", &s));  // too short to have a type
  CHECK_FALSE(nmea_from_gpsd_line("", &s));
  CHECK_FALSE(nmea_from_gpsd_line("$GPRMC,1*00", nullptr));
  CHECK(s == "unchanged");
  std::string longest = "$GPTXT," + std::string(kMaxNmea - 7, 'x');
  CHECK(nmea_from_gpsd_line(longest + "\r\n", &s));
  CHECK_FALSE(nmea_from_gpsd_line(longest + "x", &s));
}

TEST_CASE("a satellite sent once per band is a signal per band, by carrier",
          "[location][gpsd]") {
  // As a dual-band u-blox reports through gpsd: L1 with no sigid (0), L2 with
  // one; GLONASS with its frequency slot as freqid (slot + 7).
  const std::string line =
      R"({"class":"SKY","device":"/dev/ttyACM0","satellites":[)"
      R"({"PRN":2,"gnssid":0,"svid":2,"el":21.0,"az":58.0,"ss":19.0,"used":true},)"
      R"({"PRN":2,"gnssid":0,"svid":2,"sigid":4,"el":21.0,"az":58.0,"ss":12.0,"used":false},)"
      R"({"PRN":80,"gnssid":6,"svid":16,"freqid":6,"el":58.0,"az":49.0,"ss":33.0,"used":true},)"
      R"({"PRN":80,"gnssid":6,"svid":16,"sigid":2,"freqid":6,"el":58.0,"az":49.0,"ss":9.0,"used":false}]})";
  std::vector<Satellite> s;
  REQUIRE(satellites_from_gpsd_line(line, &s));
  REQUIRE(s.size() == 4);
  CHECK((s[0].constellation == 1 && s[0].svid == 2 && s[0].used));
  CHECK(s[0].carrier_hz == Approx(1575.42e6));
  CHECK(s[0].cn0_dbhz == Approx(19.0));
  CHECK((s[1].constellation == 1 && s[1].svid == 2 && !s[1].used));
  CHECK(s[1].carrier_hz == Approx(1227.60e6));
  CHECK(s[1].cn0_dbhz == Approx(12.0));
  CHECK((s[2].constellation == 3 && s[2].svid == 16 && s[2].used));
  CHECK(s[2].carrier_hz == Approx(1601.4375e6));  // L1, slot -1
  CHECK((s[3].constellation == 3 && s[3].svid == 16));
  CHECK(s[3].carrier_hz == Approx(1245.5625e6));  // L2, slot -1
}

TEST_CASE("with no signal ids, a satellite is one entry of unknown band",
          "[location][gpsd]") {
  // An older receiver, or one that reports no signals: the same satellite
  // twice is one, the strongest kept, used if either is.
  const std::string line =
      R"({"class":"SKY","satellites":[)"
      R"({"gnssid":0,"svid":7,"el":22.0,"az":124.0,"ss":12.0,"used":true},)"
      R"({"gnssid":0,"svid":7,"el":23.0,"az":125.0,"ss":19.0,"used":false},)"
      R"({"gnssid":2,"svid":5,"ss":30.0}]})";
  std::vector<Satellite> s;
  REQUIRE(satellites_from_gpsd_line(line, &s));
  REQUIRE(s.size() == 2);
  CHECK((s[0].constellation == 1 && s[0].svid == 7 && s[0].used));
  CHECK(s[0].cn0_dbhz == Approx(19.0));
  CHECK(s[0].elevation_deg == Approx(23.0));
  CHECK(s[0].carrier_hz == Approx(0.0));
  CHECK(s[1].carrier_hz == Approx(0.0));
}

TEST_CASE("a band a4l does not know keeps its entry, with no carrier",
          "[location][gpsd]") {
  const std::string line = R"({"class":"SKY","satellites":[)"
                           R"({"gnssid":0,"svid":7,"ss":30.0},)"
                           R"({"gnssid":0,"svid":7,"sigid":5,"ss":25.0},)"
                           R"({"gnssid":6,"svid":9,"ss":26.0},)"
                           R"({"gnssid":2,"svid":5,"sigid":6,"ss":28.0}]})";
  std::vector<Satellite> s;
  REQUIRE(satellites_from_gpsd_line(line, &s));
  REQUIRE(s.size() == 4);
  CHECK(s[0].carrier_hz == Approx(1575.42e6));
  CHECK(s[1].carrier_hz == Approx(0.0));  // GPS sigid 5: no signal
  CHECK(s[2].carrier_hz == Approx(0.0));  // GLONASS with no frequency slot
  CHECK(s[3].carrier_hz == Approx(1207.14e6));  // Galileo E5b Q
}

TEST_CASE("the third bands: L5, E5a, E6, B1C, B2a, B3I and NavIC L5",
          "[location][gpsd]") {
  // gpsd's sigid numbering for these (u-blox's), one entry each.
  const std::string line =
      R"({"class":"SKY","satellites":[)"
      R"({"gnssid":0,"svid":3,"sigid":0,"ss":40.0},)"
      R"({"gnssid":0,"svid":3,"sigid":7,"ss":38.0},)"    // GPS L5Q
      R"({"gnssid":5,"svid":2,"sigid":9,"ss":37.0},)"    // QZSS L5Q
      R"({"gnssid":5,"svid":2,"sigid":12,"ss":36.0},)"   // QZSS L1C/B
      R"({"gnssid":2,"svid":11,"sigid":3,"ss":35.0},)"   // Galileo E5aI
      R"({"gnssid":2,"svid":11,"sigid":9,"ss":34.0},)"   // Galileo E6C
      R"({"gnssid":3,"svid":20,"sigid":0,"ss":33.0},)"   // BeiDou B1I
      R"({"gnssid":3,"svid":20,"sigid":5,"ss":32.0},)"   // BeiDou B1Cp
      R"({"gnssid":3,"svid":20,"sigid":7,"ss":31.0},)"   // BeiDou B2ap
      R"({"gnssid":3,"svid":20,"sigid":10,"ss":30.0},)"  // BeiDou B3I D2
      R"({"gnssid":7,"svid":4,"sigid":0,"ss":29.0}]})";  // NavIC L5
  std::vector<Satellite> s;
  REQUIRE(satellites_from_gpsd_line(line, &s));
  REQUIRE(s.size() == 11);
  const double want[] = {1575.42e6, 1176.45e6, 1176.45e6,  1575.42e6,
                         1176.45e6, 1278.75e6, 1561.098e6, 1575.42e6,
                         1176.45e6, 1268.52e6, 1176.45e6};
  const int sys[] = {1, 1, 4, 4, 6, 6, 5, 5, 5, 5, 7};
  for (std::size_t i = 0; i < 11; ++i) {
    INFO("entry " << i);
    CHECK(s[i].constellation == sys[i]);
    CHECK(s[i].carrier_hz == Approx(want[i]));
  }
}

TEST_CASE("a report says whether it has signal ids", "[location][gpsd]") {
  std::vector<Satellite> s;
  bool banded = true;
  REQUIRE(satellites_from_gpsd_line(
      R"({"class":"SKY","satellites":[{"gnssid":0,"svid":7,"ss":30.0}]})", &s,
      &banded));
  CHECK_FALSE(banded);
  REQUIRE(satellites_from_gpsd_line(
      R"({"class":"SKY","satellites":[{"gnssid":0,"svid":7,"ss":30.0},)"
      R"({"gnssid":0,"svid":7,"sigid":4,"ss":20.0}]})",
      &s, &banded));
  CHECK(banded);
}

TEST_CASE("of gpsd's two reports a second, only the one with bands is kept",
          "[location][gpsd]") {
  SkyReports sky;
  // Before any report with signal ids, one without them is all there is.
  CHECK(sky.keep(false, nullptr));
  CHECK(sky.keep(false, nullptr));
  // Then a second at a time: without, then with.
  CHECK(sky.keep(true, nullptr));
  for (int second = 0; second < 5; ++second) {
    CHECK_FALSE(sky.keep(false, nullptr));
    CHECK(sky.keep(true, nullptr));
  }
  // The receiver stops sending signal ids: the second report without them
  // gets through, and every one after it.
  CHECK_FALSE(sky.keep(false, nullptr));
  CHECK(sky.keep(false, nullptr));
  CHECK(sky.keep(false, nullptr));
}

TEST_CASE("an untracked signal on a later band is left out",
          "[location][gpsd]") {
  const std::string line = R"({"class":"SKY","satellites":[)"
                           R"({"gnssid":0,"svid":7,"ss":30.0,"used":true},)"
                           R"({"gnssid":0,"svid":7,"sigid":4,"ss":0.0},)"
                           R"({"gnssid":0,"svid":8,"ss":0.0},)"
                           R"({"gnssid":0,"svid":8,"sigid":4,"ss":0.0},)"
                           R"({"gnssid":0,"svid":9,"sigid":4,"ss":15.0}]})";
  std::vector<Satellite> s;
  REQUIRE(satellites_from_gpsd_line(line, &s));
  // GPS 7 on L1; GPS 8 untracked, in view on L1; GPS 9 tracked on L2 only.
  REQUIRE(s.size() == 3);
  CHECK((s[0].svid == 7 && s[0].carrier_hz == Approx(1575.42e6)));
  CHECK((s[1].svid == 8 && s[1].carrier_hz == Approx(1575.42e6)));
  CHECK((s[2].svid == 9 && s[2].carrier_hz == Approx(1227.60e6)));
}

TEST_CASE("untracked satellites listed in turns stay listed",
          "[location][gpsd]") {
  auto sat = [](int svid, float cn0) {
    Satellite s{};
    s.constellation = 1;
    s.svid = svid;
    s.cn0_dbhz = cn0;
    s.carrier_hz = 1575.42e6F;
    return s;
  };
  auto svids = [](const std::vector<Satellite>& v) {
    std::vector<int> n;
    for (const Satellite& s : v)
      n.push_back(s.svid);
    return n;
  };
  SkyReports sky;
  // The receiver lists untracked 20 one second and 21 the next.
  std::vector<Satellite> a{sat(7, 30.0F), sat(20, 0.0F)};
  REQUIRE(sky.keep(true, &a));
  CHECK(svids(a) == std::vector<int>{7, 20});
  std::vector<Satellite> b{sat(7, 31.0F), sat(21, 0.0F)};
  REQUIRE(sky.keep(true, &b));
  CHECK(svids(b) == std::vector<int>{7, 21, 20});
  std::vector<Satellite> c{sat(7, 30.0F), sat(20, 0.0F)};
  REQUIRE(sky.keep(true, &c));
  CHECK(svids(c) == std::vector<int>{7, 20, 21});
  // 21 has set: listed by neither of the receiver's last two reports, gone.
  std::vector<Satellite> d{sat(7, 30.0F)};
  REQUIRE(sky.keep(true, &d));
  CHECK(svids(d) == std::vector<int>{7, 20});
  std::vector<Satellite> e{sat(7, 30.0F)};
  REQUIRE(sky.keep(true, &e));
  CHECK(svids(e) == std::vector<int>{7});
  // A tracked satellite that drops out is not carried: it has a signal, so it
  // is not one the receiver lists in turns.
  std::vector<Satellite> f{sat(7, 30.0F), sat(9, 25.0F)};
  REQUIRE(sky.keep(true, &f));
  std::vector<Satellite> g{sat(7, 30.0F)};
  REQUIRE(sky.keep(true, &g));
  CHECK(svids(g) == std::vector<int>{7});
}

TEST_CASE("untracked satellites carry only between reports of one kind",
          "[location][gpsd]") {
  Satellite seven{}, eight{};
  seven.constellation = eight.constellation = 1;
  seven.svid = 7, eight.svid = 8;
  seven.cn0_dbhz = 30.0F;
  SkyReports sky;
  // Before signal ids come, a report without them lists untracked GPS 8.
  std::vector<Satellite> plain{seven, eight};
  REQUIRE(sky.keep(false, &plain));
  // The first report with signal ids does not get GPS 8, unbanded, back.
  std::vector<Satellite> banded{seven};
  REQUIRE(sky.keep(true, &banded));
  CHECK(banded.size() == 1);
}
