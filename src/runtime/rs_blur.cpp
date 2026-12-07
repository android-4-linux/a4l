// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code (see rs_blur.h). No GPL-3.0 sources.
#include "runtime/rs_blur.h"

#include <algorithm>
#include <cmath>

namespace acl::runtime {

std::vector<float> rs_blur_weights(float radius) {
  if (!(radius > 0.0f) || radius > 25.0f)
    return {};
  const int taps = static_cast<int>(std::ceil(radius));
  const float sigma = 0.4f * radius + 0.6f;
  std::vector<float> w(static_cast<std::size_t>(2 * taps + 1));
  float sum = 0.0f;
  for (int i = -taps; i <= taps; ++i) {
    const float v =
        std::exp(-static_cast<float>(i * i) / (2.0f * sigma * sigma));
    w[static_cast<std::size_t>(i + taps)] = v;
    sum += v;
  }
  for (float& v : w)
    v /= sum;
  return w;
}

bool rs_blur(const std::uint8_t* in,
             std::uint8_t* out,
             int width,
             int height,
             int channels,
             float radius) {
  const std::vector<float> w = rs_blur_weights(radius);
  if (w.empty() || in == nullptr || out == nullptr || in == out || width <= 0 ||
      height <= 0 || (channels != 1 && channels != 4) || width > (1 << 15) ||
      height > (1 << 15))
    return false;
  const int taps = static_cast<int>(w.size() / 2);
  const std::size_t row = static_cast<std::size_t>(width) * channels;
  // Horizontal pass into floats, then vertical pass into bytes.
  std::vector<float> mid(row * static_cast<std::size_t>(height));
  for (int y = 0; y < height; ++y) {
    const std::uint8_t* src = in + static_cast<std::size_t>(y) * row;
    float* dst = mid.data() + static_cast<std::size_t>(y) * row;
    for (int x = 0; x < width; ++x) {
      for (int c = 0; c < channels; ++c) {
        float acc = 0.0f;
        for (int k = -taps; k <= taps; ++k) {
          const int xx = std::clamp(x + k, 0, width - 1);
          acc += w[static_cast<std::size_t>(k + taps)] *
                 src[static_cast<std::size_t>(xx) * channels + c];
        }
        dst[static_cast<std::size_t>(x) * channels + c] = acc;
      }
    }
  }
  for (int y = 0; y < height; ++y) {
    std::uint8_t* dst = out + static_cast<std::size_t>(y) * row;
    for (std::size_t i = 0; i < row; ++i) {
      float acc = 0.0f;
      for (int k = -taps; k <= taps; ++k) {
        const int yy = std::clamp(y + k, 0, height - 1);
        acc += w[static_cast<std::size_t>(k + taps)] *
               mid[static_cast<std::size_t>(yy) * row + i];
      }
      dst[i] = static_cast<std::uint8_t>(std::clamp(acc + 0.5f, 0.0f, 255.0f));
    }
  }
  return true;
}

}  // namespace acl::runtime
