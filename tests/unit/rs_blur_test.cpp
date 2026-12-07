// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test code. No GPL-3.0 sources.
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <vector>

#include "runtime/rs_blur.h"

using acl::runtime::rs_blur;
using acl::runtime::rs_blur_weights;

TEST_CASE("the blur kernel is a normalized, symmetric Gaussian", "[rs]") {
  const std::vector<float> w = rs_blur_weights(10.0f);
  REQUIRE(w.size() == 21);  // ceil(10) taps each side
  float sum = 0.0f;
  for (float v : w)
    sum += v;
  CHECK(std::fabs(sum - 1.0f) < 1e-5f);
  for (std::size_t i = 0; i < w.size() / 2; ++i)
    CHECK(w[i] == w[w.size() - 1 - i]);
  CHECK(w[10] > w[9]);
  CHECK(rs_blur_weights(2.5f).size() == 7);  // ceil(2.5) = 3
  CHECK(rs_blur_weights(0.0f).empty());
  CHECK(rs_blur_weights(-1.0f).empty());
  CHECK(rs_blur_weights(25.5f).empty());
  CHECK(rs_blur_weights(NAN).empty());
}

TEST_CASE("a flat image stays flat, and a step is spread", "[rs]") {
  constexpr int kW = 32, kH = 8;
  std::vector<std::uint8_t> in(kW * kH * 4), out(in.size());
  for (int y = 0; y < kH; ++y) {
    for (int x = 0; x < kW; ++x) {
      std::uint8_t* p = &in[(y * kW + x) * 4];
      p[0] = x < kW / 2 ? 255 : 0;  // red left
      p[1] = 40;                    // flat
      p[2] = x < kW / 2 ? 0 : 255;  // blue right
      p[3] = 255;
    }
  }
  REQUIRE(rs_blur(in.data(), out.data(), kW, kH, 4, 5.0f));
  const std::uint8_t* seam = &out[(4 * kW + kW / 2) * 4];
  CHECK(seam[0] > 60);
  CHECK(seam[2] > 60);
  for (int i = 0; i < kW * kH; ++i) {
    CHECK(out[i * 4 + 1] == 40);   // flat channel unchanged
    CHECK(out[i * 4 + 3] == 255);  // so is alpha
  }
  CHECK(out[0] == 255);  // far left keeps its red: the edge repeats
  CHECK(out[(kW - 1) * 4 + 2] == 255);
}

TEST_CASE("one channel, and what the blur refuses", "[rs]") {
  std::vector<std::uint8_t> in(16 * 16, 0), out(in.size(), 7);
  for (int y = 0; y < 16; ++y)
    in[y * 16] = 255;  // a column at the left edge
  REQUIRE(rs_blur(in.data(), out.data(), 16, 16, 1, 3.0f));
  CHECK(out[0] > out[1]);
  CHECK(out[1] > 0);
  CHECK(out[15] == 0);
  std::vector<std::uint8_t> keep = out;
  CHECK_FALSE(rs_blur(in.data(), in.data(), 16, 16, 1, 3.0f));  // in place
  CHECK_FALSE(rs_blur(in.data(), out.data(), 16, 16, 3, 3.0f));
  CHECK_FALSE(rs_blur(in.data(), out.data(), 0, 16, 1, 3.0f));
  CHECK_FALSE(rs_blur(in.data(), out.data(), 16, 16, 1, 30.0f));
  CHECK_FALSE(rs_blur(nullptr, out.data(), 16, 16, 1, 3.0f));
  CHECK(out == keep);
}
