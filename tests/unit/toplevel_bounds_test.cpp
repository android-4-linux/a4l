// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test code. No GPL-3.0 sources.
#include <catch2/catch_test_macros.hpp>

#include "wm/toplevel_bounds.h"

using acl::wm::scale_within;
using acl::wm::size_within_bounds;

TEST_CASE("a window larger than the work area opens at the work area",
          "[wm][bounds]") {
  int w = 0, h = 0;
  // GNOME on a 2560x1440 screen with its 32-unit top bar.
  REQUIRE(size_within_bounds(0, 0, 2560, 1440, 2560, 1408, &w, &h));
  CHECK(w == 2560);
  CHECK(h == 1408);
  // Too wide only: the height is kept.
  REQUIRE(size_within_bounds(0, 0, 1920, 1000, 1800, 1080, &w, &h));
  CHECK(w == 1800);
  CHECK(h == 1000);
}

TEST_CASE("the bounds change nothing that needs no change", "[wm][bounds]") {
  int w = -1, h = -1;
  // The window fits.
  CHECK_FALSE(size_within_bounds(0, 0, 1280, 800, 2560, 1408, &w, &h));
  CHECK_FALSE(size_within_bounds(0, 0, 2560, 1408, 2560, 1408, &w, &h));
  // No bounds were sent (a compositor before xdg-shell 4, or a kiosk).
  CHECK_FALSE(size_within_bounds(0, 0, 2560, 1440, 0, 0, &w, &h));
  // The compositor named a size: that is taken as it is, bounds or not.
  CHECK_FALSE(size_within_bounds(2560, 1440, 2560, 1440, 2560, 1408, &w, &h));
  CHECK(w == -1);
  CHECK(h == -1);
}

TEST_CASE("a window over the limit is drawn at a smaller scale",
          "[wm][bounds]") {
  // A 5120x2160 monitor and a driver that draws 4096.
  CHECK(scale_within(4096, 120, 5120, 2160) == 96);
  // The height counts too, and the scale wanted: 2560 units at 2.
  CHECK(scale_within(4096, 120, 2160, 5120) == 96);
  CHECK(scale_within(4096, 240, 2560, 1440) == 192);
  // Rounded down: never over.
  CHECK(scale_within(4096, 120, 4097, 100) == 119);
  // Within the limit, or none known, or no size yet: as wanted.
  CHECK(scale_within(4096, 120, 4096, 2160) == 120);
  CHECK(scale_within(4096, 180, 2560, 1440) == 180);
  CHECK(scale_within(0, 120, 5120, 2160) == 120);
  CHECK(scale_within(4096, 120, 0, 0) == 120);
  // a4l draws at no scale under a half.
  CHECK(scale_within(1024, 120, 5120, 2160) == 60);
}
