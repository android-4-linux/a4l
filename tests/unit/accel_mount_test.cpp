// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test code. No GPL-3.0 sources.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "svc/sensor/accel_mount.h"

using acl::svc::iio_accel_to_android;
using acl::svc::MountMatrix;
using acl::svc::parse_mount_matrix;
using Catch::Approx;

TEST_CASE("a PinePhone Pro's readings are Android's", "[sensor][mount]") {
  MountMatrix mm;
  REQUIRE(parse_mount_matrix("1, 0, 0; 0, -1, 0; 0, 0, 1\n", &mm));
  float out[3];
  // Lying screen up: Android reads +g out of the screen.
  const float flat[3] = {-0.7f, -0.7f, -10.2f};
  iio_accel_to_android(mm, flat, out);
  CHECK(out[2] == Approx(10.2f));
  // Held upright: +g toward the screen's top.
  const float upright[3] = {-0.2f, 9.8f, -0.5f};
  iio_accel_to_android(mm, upright, out);
  CHECK(out[1] == Approx(9.8f));
  CHECK(out[0] == Approx(0.2f));
  // Its top to the left (Android's landscape): +g toward the screen's right.
  const float left[3] = {-9.9f, 0.0f, -0.6f};
  iio_accel_to_android(mm, left, out);
  CHECK(out[0] == Approx(9.9f));
  CHECK(out[2] == Approx(0.6f));
}

TEST_CASE("a matrix that is not one is not taken", "[sensor][mount]") {
  MountMatrix mm;
  mm.m[0] = 7;
  CHECK_FALSE(parse_mount_matrix("", &mm));
  CHECK_FALSE(parse_mount_matrix("1, 0, 0; 0, 1, 0", &mm));
  CHECK_FALSE(parse_mount_matrix("1, 0, 0; 0, 0, 0; 0, 0, 1", &mm));
  CHECK_FALSE(parse_mount_matrix("a, b, c; d, e, f; g, h, i", &mm));
  CHECK(mm.m[0] == 7);
  // With none, the chip's axes are the device's, and the sign is still turned.
  const MountMatrix none;
  const float flat[3] = {0, 0, -9.8f};
  float out[3];
  iio_accel_to_android(none, flat, out);
  CHECK(out[2] == Approx(9.8f));
  // A matrix of fractions (a chip soldered at an angle) reads as written.
  REQUIRE(parse_mount_matrix("0.5, 0, 0; 0, 0, -1; 0, 1, 0", &mm));
  CHECK(mm.m[0] == Approx(0.5f));
  CHECK(mm.m[5] == Approx(-1.0f));
}
