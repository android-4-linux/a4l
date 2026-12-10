// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test code. No GPL-3.0 sources.
#include <catch2/catch_test_macros.hpp>

#include "wm/toplevel_bounds.h"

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
