// SPDX-License-Identifier: Apache-2.0
// Provenance: original; Android SDK docs (android.media.CamcorderProfile). No
// GPL-3.0 sources.
//
// The qualities of android.media.CamcorderProfile a camera has: those whose
// frame size it can deliver. LOW and HIGH are its smallest and largest.
#pragma once

#include <array>
#include <charconv>
#include <optional>
#include <string_view>

namespace acl::svc::camera {

struct Profile {
  int quality;  // CamcorderProfile.QUALITY_*
  int width, height;
  int video_bit_rate;
};

// From the smallest frame to the largest.
inline constexpr std::array<Profile, 8> kProfiles{{
    {2, 176, 144, 192'000},       // QCIF
    {7, 320, 240, 512'000},       // QVGA
    {3, 352, 288, 1'000'000},     // CIF
    {9, 640, 480, 2'000'000},     // VGA
    {4, 720, 480, 2'500'000},     // 480P
    {5, 1280, 720, 8'000'000},    // 720P
    {6, 1920, 1080, 16'000'000},  // 1080P
    {8, 3840, 2160, 48'000'000},  // 2160P
}};

// Whether `sizes` ("1280x720,640x480", as Camera.Parameters lists them) has
// this one.
constexpr bool has_size(std::string_view sizes, int width, int height) {
  while (!sizes.empty()) {
    const std::size_t comma = sizes.find(',');
    const std::string_view one = sizes.substr(0, comma);
    sizes = comma == std::string_view::npos ? std::string_view{}
                                            : sizes.substr(comma + 1);
    const std::size_t x = one.find('x');
    if (x == std::string_view::npos)
      continue;
    int w = 0, h = 0;
    std::from_chars(one.data(), one.data() + x, w);
    std::from_chars(one.data() + x + 1, one.data() + one.size(), h);
    if (w == width && h == height)
      return true;
  }
  return false;
}

// The profile of a quality on a camera with these sizes. 480P is 640x480 on a
// camera without 720x480, as on many devices. None for a quality the camera
// does not have, a time-lapse one and a high-speed one.
constexpr std::optional<Profile> profile_for(std::string_view sizes,
                                             int quality) {
  constexpr int kLow = 0, kHigh = 1, k480p = 4;
  std::optional<Profile> found;
  for (Profile p : kProfiles) {
    if (p.quality == k480p && !has_size(sizes, p.width, p.height))
      p.width = 640;
    if (!has_size(sizes, p.width, p.height))
      continue;
    if (p.quality == quality)
      return p;
    if (quality == kLow && !found)
      found = p;
    if (quality == kHigh)
      found = p;
  }
  if (found)
    found->quality = quality;
  return found;
}

}  // namespace acl::svc::camera
