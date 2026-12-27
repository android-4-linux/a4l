// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test; the Android SDK's android.graphics.ImageFormat
// (NV21, YV12). No GPL-3.0 sources.
//
// svc/camera: the bytes a PreviewCallback is given for a camera's frame, and
// the preview Camera.Parameters asks for.

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "svc/camera/camera.h"
#include "svc/camera/picture.h"

using acl::svc::camera::Picture;
using Bytes = std::vector<std::uint8_t>;

namespace {

// 4x4, rows padded to 6 bytes with 99, which must not be seen in the result.
const Bytes kY = {1, 2,  3,  4,  99, 99, 5,  6,  7,  8,  99, 99,
                  9, 10, 11, 12, 99, 99, 13, 14, 15, 16, 99, 99};
const Bytes kUv = {50, 60, 51, 61, 99, 99, 52, 62, 53, 63, 99, 99};
// The same luma as YUYV, 10 bytes a row. Each pair of rows has chroma one
// either side of the NV12 picture's.
const Bytes kYuyv = {1,  49, 2,  59, 3,  50, 4,  60, 99, 99, 5,  51, 6,  61,
                     7,  52, 8,  62, 99, 99, 9,  51, 10, 61, 11, 52, 12, 62,
                     99, 99, 13, 53, 14, 63, 15, 54, 16, 64, 99, 99};

Picture nv12() {
  return {4, 4, kY.data(), 6, kUv.data(), 6};
}
Picture yuyv() {
  return {4, 4, kYuyv.data(), 10, nullptr, 0};
}

}  // namespace

TEST_CASE("camera: NV21 is the luma, then Cr,Cb pairs", "[camera]") {
  const Bytes want = {1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12,
                      13, 14, 15, 16, 60, 50, 61, 51, 62, 52, 63, 53};
  Bytes got;
  acl::svc::camera::to_preview_bytes(nv12(), false, &got);
  CHECK(got == want);
  acl::svc::camera::to_preview_bytes(yuyv(), false, &got);
  CHECK(got == want);
}

TEST_CASE("camera: YV12 is the luma, Cr, Cb, in rows of 16 bytes", "[camera]") {
  Bytes got;
  acl::svc::camera::to_preview_bytes(nv12(), true, &got);
  REQUIRE(got.size() == 16 * 4 + 2 * 16 * 2);
  CHECK(Bytes(got.begin(), got.begin() + 5) == Bytes{1, 2, 3, 4, 0});
  CHECK(Bytes(got.begin() + 48, got.begin() + 52) == Bytes{13, 14, 15, 16});
  CHECK(Bytes(got.begin() + 64, got.begin() + 67) == Bytes{60, 61, 0});
  CHECK(Bytes(got.begin() + 80, got.begin() + 82) == Bytes{62, 63});
  CHECK(Bytes(got.begin() + 96, got.begin() + 98) == Bytes{50, 51});
  CHECK(Bytes(got.begin() + 112, got.begin() + 114) == Bytes{52, 53});
}

TEST_CASE("camera: YUYV and padded NV12 to NV12", "[camera]") {
  for (const Picture& p : {nv12(), yuyv()}) {
    Bytes y(5 * 4, 7);
    Bytes uv(5 * 2, 7);
    acl::svc::camera::to_nv12(p, y.data(), 5, uv.data(), 5);
    CHECK(y == Bytes{1, 2,  3,  4,  7, 5,  6,  7,  8,  7,
                     9, 10, 11, 12, 7, 13, 14, 15, 16, 7});
    CHECK(uv == Bytes{50, 60, 51, 61, 7, 52, 62, 53, 63, 7});
  }
}

TEST_CASE("camera: the preview the parameters ask for", "[camera]") {
  using acl::svc::camera::preview_config;
  using acl::svc::camera::unflatten;
  auto c = preview_config(
      unflatten("preview-size=1280x720;preview-format=yuv420p;"
                "preview-fps-range=(15000,30000);preview-frame-rate=30"));
  CHECK(c.width == 1280);
  CHECK(c.height == 720);
  CHECK(c.yv12);
  CHECK(c.min_fps == 15);
  CHECK(c.max_fps == 30);
  // The older setting lowers the rate, and what is not sense is left out.
  c = preview_config(
      unflatten("preview-size=x;preview-format=yuv420sp;"
                "preview-fps-range=(15000,30000);preview-frame-rate=10"));
  CHECK(c.width == 640);
  CHECK(c.height == 480);
  CHECK_FALSE(c.yv12);
  CHECK(c.min_fps == 10);
  CHECK(c.max_fps == 10);
  c = preview_config(unflatten("preview-fps-range=(0,0)"));
  CHECK(c.min_fps == 15);
  CHECK(c.max_fps == 30);
}

TEST_CASE("a picture as RGBA, from NV12 and YUYV", "[camera]") {
  // White, black, then BT.601 limited red over a padded row.
  const std::uint8_t y[] = {235, 235, 16, 16, 81, 81, 0, 0,
                            235, 235, 16, 16, 81, 81, 0, 0};
  const std::uint8_t uv[] = {128, 128, 128, 128, 90, 240, 0, 0};
  acl::svc::camera::Picture p;
  p.width = 6;
  p.height = 2;
  p.y = y;
  p.y_stride = 8;
  p.uv = uv;
  p.uv_stride = 8;
  std::vector<std::uint8_t> out;
  acl::svc::camera::to_rgba(p, 6, false, &out);
  REQUIRE(out.size() == 6 * 2 * 4);
  const auto close = [&out](std::size_t px, int r, int g, int b) {
    return std::abs(out[px * 4] - r) <= 2 &&
           std::abs(out[px * 4 + 1] - g) <= 2 &&
           std::abs(out[px * 4 + 2] - b) <= 2 && out[px * 4 + 3] == 255;
  };
  CHECK(close(0, 255, 255, 255));
  CHECK(close(3, 0, 0, 0));
  CHECK(close(5, 255, 0, 0));
  CHECK(close(11, 255, 0, 0));

  const std::uint8_t yuyv[] = {81, 90, 81, 240};
  p = {};
  p.width = 2;
  p.height = 1;
  p.y = yuyv;
  p.y_stride = 4;
  acl::svc::camera::to_rgba(p, 6, false, &out);
  CHECK(close(1, 255, 0, 0));

  // Full range: the luma as it is, whatever the matrix.
  const std::uint8_t grey[] = {77, 128, 77, 128};
  p.y = grey;
  acl::svc::camera::to_rgba(p, 1, true, &out);
  CHECK(close(0, 77, 77, 77));
}
