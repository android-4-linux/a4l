// SPDX-License-Identifier: Apache-2.0
// Provenance: original; Android SDK docs (android.media.CamcorderProfile). No
// GPL-3.0 sources.
#include <catch2/catch_test_macros.hpp>

#include "svc/camera/profiles.h"

using acl::svc::camera::profile_for;

TEST_CASE("A camera has the video qualities of its frame sizes", "[camera]") {
  constexpr std::string_view sizes = "1920x1080,1280x720,640x480,320x240";
  CHECK(profile_for(sizes, 6)->height == 1080);
  CHECK(profile_for(sizes, 5)->width == 1280);
  CHECK(profile_for(sizes, 4)->width == 640);  // 480P without 720x480
  CHECK(profile_for("720x480,640x480", 4)->width == 720);
  CHECK_FALSE(profile_for(sizes, 8));     // 2160P
  CHECK_FALSE(profile_for(sizes, 3));     // CIF
  CHECK_FALSE(profile_for(sizes, 1005));  // a time lapse
  CHECK_FALSE(profile_for(sizes, 2004));  // high speed

  const auto low = profile_for(sizes, 0), high = profile_for(sizes, 1);
  CHECK((low->width == 320 && low->quality == 0));
  CHECK((high->width == 1920 && high->quality == 1));
}

TEST_CASE("No camera, or an odd list of sizes, has no video quality",
          "[camera]") {
  for (const std::string_view sizes :
       {"", ",", "x", "1280", "1280x", "x720", "1281x720", "12800x720"}) {
    CHECK_FALSE(profile_for(sizes, 0));
    CHECK_FALSE(profile_for(sizes, 1));
    CHECK_FALSE(profile_for(sizes, 5));
  }
}
