// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test code. No GPL-3.0 sources.
#include <catch2/catch_test_macros.hpp>

#include "wm/window_rotation.h"

using acl::wm::fullscreen_for;
using acl::wm::FullscreenMode;
using acl::wm::kRotate270;
using acl::wm::kRotate90;
using acl::wm::kRotateNone;
using acl::wm::rotate_point;
using acl::wm::rotation_for;

TEST_CASE("landscape is followed on an upright window that fills its screen",
          "[wm][rotation]") {
  // A phone's shell: 360x720 units, maximized.
  CHECK(rotation_for(kRotate90, 360, 720, true) == kRotate90);
  CHECK(rotation_for(kRotate270, 360, 720, true) == kRotate270);
  // The window is landscape already (the phone docked, a tablet).
  CHECK(rotation_for(kRotate90, 1280, 720, true) == kRotateNone);
  CHECK(rotation_for(kRotate90, 720, 720, true) == kRotateNone);
  // A floating window on a desktop is the user's shape.
  CHECK(rotation_for(kRotate90, 360, 720, false) == kRotateNone);
  // The app asked for nothing, or for something a4l does not present at.
  CHECK(rotation_for(kRotateNone, 360, 720, true) == kRotateNone);
  CHECK(rotation_for(2, 360, 720, true) == kRotateNone);
  // No size was named yet.
  CHECK(rotation_for(kRotate90, 0, 0, true) == kRotateNone);
}

TEST_CASE("a point on the window is the turned picture's point",
          "[wm][rotation]") {
  double x = -1, y = -1;
  // Measured on a PinePhone Pro under KWin, window 360x720: the picture's top
  // left corner was touched at 323,27 turned 90 and at 41,688 turned 270.
  rotate_point(kRotate90, 360, 720, 323, 27, &x, &y);
  CHECK(x == 27);
  CHECK(y == 37);
  rotate_point(kRotate270, 360, 720, 41, 688, &x, &y);
  CHECK(x == 32);
  CHECK(y == 41);
  // The window's corners are the picture's.
  rotate_point(kRotate90, 360, 720, 360, 0, &x, &y);
  CHECK(x == 0);
  CHECK(y == 0);
  rotate_point(kRotate90, 360, 720, 0, 720, &x, &y);
  CHECK(x == 720);
  CHECK(y == 360);
  rotate_point(kRotate270, 360, 720, 0, 720, &x, &y);
  CHECK(x == 0);
  CHECK(y == 0);
  // Not turned: as it came.
  rotate_point(kRotateNone, 360, 720, 12, 34, &x, &y);
  CHECK(x == 12);
  CHECK(y == 34);
}

TEST_CASE("an app that hides its bars gets the screen where it fills one",
          "[wm][rotation]") {
  // A phone's shell: the window is maximized, the bars are the shell's.
  CHECK(fullscreen_for(FullscreenMode::kFilling, true, true));
  // A floating window on a desktop keeps its shape.
  CHECK_FALSE(fullscreen_for(FullscreenMode::kFilling, true, false));
  // The app shows its bars again.
  CHECK_FALSE(fullscreen_for(FullscreenMode::kFilling, false, true));
  // ACL_FULLSCREEN=app: wherever the app asks, and only when it does.
  CHECK(fullscreen_for(FullscreenMode::kAlways, true, false));
  CHECK_FALSE(fullscreen_for(FullscreenMode::kAlways, false, true));
  // ACL_FULLSCREEN=off.
  CHECK_FALSE(fullscreen_for(FullscreenMode::kNever, true, true));
}
