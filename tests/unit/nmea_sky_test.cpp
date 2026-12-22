// SPDX-License-Identifier: Apache-2.0
// Provenance: original tests; sentences made up for them in the NMEA 0183
// layout, the position being the one of NMEA's published example. No GPL-3.0
// sources.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

#include "svc/location/nmea_sky.h"

using acl::svc::location::accuracy_from_hdop;
using acl::svc::location::kMaxSatellites;
using acl::svc::location::nmea_sentence_valid;
using acl::svc::location::nmea_split;
using acl::svc::location::NmeaSky;
using acl::svc::location::parse_nmea_sky;
using acl::svc::location::Satellite;
using Catch::Approx;

namespace {
std::string sentence(const std::string& body) {
  unsigned sum = 0;
  for (const char c : body)
    sum ^= static_cast<unsigned char>(c);
  static const char* digits = "0123456789ABCDEF";
  return "$" + body + "*" + digits[sum >> 4] + digits[sum & 15];
}

NmeaSky sky_of(const std::string& text) {
  return parse_nmea_sky(nmea_split(text));
}

const Satellite* find(const NmeaSky& sky, int constellation, int svid) {
  for (const Satellite& s : sky.satellites) {
    if (s.constellation == constellation && s.svid == svid)
      return &s;
  }
  return nullptr;
}
}  // namespace

TEST_CASE("an NMEA sentence is checked before it is read", "[location][nmea]") {
  // The checksum of NMEA's own example.
  CHECK(nmea_sentence_valid(
      "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47"));
  CHECK_FALSE(nmea_sentence_valid(
      "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*48"));
  CHECK_FALSE(nmea_sentence_valid(""));
  CHECK_FALSE(nmea_sentence_valid("$*00"));
  CHECK_FALSE(nmea_sentence_valid("GPGSV,1,1,00*79"));
  CHECK_FALSE(nmea_sentence_valid("$GPGSV,1,1,00*7"));
  CHECK_FALSE(nmea_sentence_valid("$GPGSV,1,1,00*zz"));
  CHECK_FALSE(nmea_sentence_valid(sentence("GPGSV,1,1,\x01")));
  CHECK_FALSE(nmea_sentence_valid(sentence("GPTXT," + std::string(200, 'x'))));
  // Lower-case checksum digits, as some receivers write them.
  CHECK(nmea_sentence_valid("$GPGSV,1,1,00*79"));
  const std::string text = sentence("GPGSV,1,1,00") + "\r\n" + "junk\r\n" +
                           sentence("GLGSV,1,1,00") + "\n";
  CHECK(nmea_split(text).size() == 2);
  CHECK(nmea_split("").empty());
}

TEST_CASE("satellites in view come from GSV, used ones from GSA",
          "[location][nmea]") {
  const NmeaSky sky = sky_of(
      sentence("GPGSV,2,1,06,04,26,133,31,05,17,319,,07,75,296,44,40,30,180,"
               "38,1") +
      "\r\n" + sentence("GPGSV,2,2,06,09,60,149,40,194,55,100,33,1") + "\r\n" +
      sentence("GLGSV,1,1,02,66,80,274,35,76,78,247,,1") + "\r\n" +
      sentence("GAGSV,1,1,01,311,45,090,29,7") + "\r\n" +
      sentence("GBGSV,1,1,01,12,20,200,27,1") + "\r\n" +
      sentence("GPGSA,A,3,04,07,09,,,,,,,,,,2.5,1.2,2.1,1") + "\r\n" +
      sentence("GNGSA,A,3,66,,,,,,,,,,,,2.5,1.2,2.1,2") + "\r\n" +
      sentence("GNGSA,A,3,11,,,,,,,,,,,,2.5,1.2,2.1,3") + "\r\n");
  REQUIRE(sky.satellites.size() == 10);
  CHECK(sky.complete);
  CHECK(sky.fix);
  CHECK(sky.hdop == Approx(1.2F));

  const Satellite* g4 = find(sky, 1, 4);
  REQUIRE(g4 != nullptr);
  CHECK(g4->elevation_deg == Approx(26.0F));
  CHECK(g4->azimuth_deg == Approx(133.0F));
  CHECK(g4->cn0_dbhz == Approx(31.0F));
  CHECK(g4->used);
  CHECK(g4->carrier_hz == Approx(1575.42e6F));

  const Satellite* g5 = find(sky, 1, 5);
  REQUIRE(g5 != nullptr);
  CHECK(g5->cn0_dbhz == 0.0F);  // in view, not tracked
  CHECK_FALSE(g5->used);

  // NMEA 40 is SBAS 127; 194 is QZSS; GLONASS 66 is slot 2.
  CHECK(find(sky, 2, 127) != nullptr);
  CHECK(find(sky, 4, 194) != nullptr);
  const Satellite* r2 = find(sky, 3, 2);
  REQUIRE(r2 != nullptr);
  CHECK(r2->used);
  CHECK(r2->carrier_hz == 0.0F);
  CHECK_FALSE(find(sky, 3, 12)->used);
  // Galileo offset by 300; the GSA with system 3 names Galileo 11, and no
  // GPS 11 is in view to take it for.
  const Satellite* e11 = find(sky, 6, 11);
  REQUIRE(e11 != nullptr);
  CHECK(e11->used);
  CHECK(e11->carrier_hz == 0.0F);
  CHECK(find(sky, 5, 12) != nullptr);
}

TEST_CASE("a receiver with no fix has satellites and no dilution",
          "[location][nmea]") {
  // What a modem's receiver gives indoors.
  const NmeaSky sky =
      sky_of(sentence("GPGSA,A,1,,,,,,,,,,,,,,,,") + "\r\n" +
             sentence("GPGSV,1,1,02,04,26,133,,05,17,319,,1") + "\r\n" +
             sentence("GPGGA,,,,,,0,,,,,,,,") + "\r\n");
  CHECK(sky.satellites.size() == 2);
  CHECK_FALSE(sky.fix);
  CHECK(sky.hdop == 0.0F);
  CHECK_FALSE(sky.satellites[0].used);
}

TEST_CASE("GGA's dilution is taken over a GSA's, without the 4.10 fields",
          "[location][nmea]") {
  const NmeaSky sky = sky_of(
      sentence("GPGSA,A,3,04,,,,,,,,,,,,2.5,1.9,2.1") + "\r\n" +
      sentence("GPGSV,1,1,01,04,26,133,31") + "\r\n" +
      sentence(
          "GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,") +
      "\r\n");
  CHECK(sky.fix);
  CHECK(sky.hdop == Approx(0.9F));
  REQUIRE(sky.satellites.size() == 1);
  CHECK(sky.satellites[0].used);
  CHECK(sky.satellites[0].carrier_hz == 0.0F);
  CHECK(accuracy_from_hdop(sky.hdop) == Approx(4.5));
}

TEST_CASE("sentences that are not what they say are read as far as they go",
          "[location][nmea]") {
  // Short ones, fields that are not numbers, a satellite number of no system.
  const NmeaSky sky =
      sky_of(sentence("GPGSV") + "\r\n" + sentence("GPGSV,1,1") + "\r\n" +
             sentence("GPGSV,1,1,03,xx,26,133,31,99,10,10,10,04,ab,cd,ef") +
             "\r\n" + sentence("GPGSA,A,3") + "\r\n" +
             sentence("GPGSA,A,x,04,,,,,,,,,,,,2.5,1.2,2.1") + "\r\n" +
             sentence("GPGGA,1,2") + "\r\n" +
             sentence("GPGGA,,,,,,1,,9999,,,,,,") + "\r\n" +
             sentence("GPXYZ,1") + "\r\n" + sentence("GSV,1,1,01,04") + "\r\n");
  REQUIRE(sky.satellites.size() == 1);
  CHECK(sky.satellites[0].svid == 4);
  CHECK(sky.satellites[0].elevation_deg == 0.0F);
  CHECK(sky.fix);  // the GGA says so
  CHECK(sky.hdop == 0.0F);

  // The second of three GSV sentences has not come yet.
  const NmeaSky part = sky_of(sentence("GPGSV,3,1,10,04,26,133,31") + "\r\n" +
                              sentence("GPGSV,3,3,10,27,26,071,") + "\r\n" +
                              sentence("GLGSV,1,1,01,66,80,274,35") + "\r\n");
  CHECK(part.satellites.size() == 3);
  CHECK_FALSE(part.complete);

  std::string many;
  for (int i = 0; i < 60; ++i)
    many += sentence(
                "GPGSV,9,1,99,01,10,10,10,02,10,10,10,03,10,10,10,04,10,"
                "10,10") +
            "\r\n";
  CHECK(sky_of(many).satellites.size() == kMaxSatellites);
}
