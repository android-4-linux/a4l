// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test code. No GPL-3.0 sources.
#include <catch2/catch_test_macros.hpp>

#include <vector>

#include "gfx/egl_attribs.h"

using acl::gfx::egl_surface_type_swapped;
using acl::gfx::kEglNone;
using acl::gfx::kEglPbufferBit;
using acl::gfx::kEglSurfaceType;
using acl::gfx::kEglWindowBit;

TEST_CASE("a pbuffer config request becomes a window config request",
          "[gfx][egl]") {
  constexpr int kRedSize = 0x3024;
  constexpr int kPixmapBit = 0x0002;
  const int pbuffer[] = {kRedSize, 8, kEglSurfaceType, kEglPbufferBit,
                         kEglNone};
  CHECK(
      egl_surface_type_swapped(pbuffer, kEglPbufferBit, kEglWindowBit) ==
      std::vector<int>{kRedSize, 8, kEglSurfaceType, kEglWindowBit, kEglNone});
  // The other bits of the surface type stay.
  const int both[] = {kEglSurfaceType, kEglPbufferBit | kPixmapBit, kEglNone};
  CHECK(
      egl_surface_type_swapped(both, kEglPbufferBit, kEglWindowBit) ==
      std::vector<int>{kEglSurfaceType, kEglWindowBit | kPixmapBit, kEglNone});
  // And the other way, for a display with pbuffer configs only.
  const int window[] = {kEglSurfaceType, kEglWindowBit, kEglNone};
  CHECK(egl_surface_type_swapped(window, kEglWindowBit, kEglPbufferBit) ==
        std::vector<int>{kEglSurfaceType, kEglPbufferBit, kEglNone});
}

TEST_CASE("a config request that needs no change gives nothing to retry",
          "[gfx][egl]") {
  constexpr int kRedSize = 0x3024;
  CHECK(
      egl_surface_type_swapped(nullptr, kEglPbufferBit, kEglWindowBit).empty());
  const int none[] = {kEglNone};
  CHECK(egl_surface_type_swapped(none, kEglPbufferBit, kEglWindowBit).empty());
  // No surface type asked for, or one that is not the kind to replace.
  const int no_type[] = {kRedSize, 8, kEglNone};
  CHECK(
      egl_surface_type_swapped(no_type, kEglPbufferBit, kEglWindowBit).empty());
  const int window[] = {kEglSurfaceType, kEglWindowBit, kEglNone};
  CHECK(
      egl_surface_type_swapped(window, kEglPbufferBit, kEglWindowBit).empty());
  // Something with no terminator in a config list's length is not one.
  std::vector<int> endless(400, kRedSize);
  endless.push_back(kEglNone);
  CHECK(egl_surface_type_swapped(endless.data(), kEglPbufferBit, kEglWindowBit)
            .empty());
}

TEST_CASE("an ES 1 config request becomes an ES 2 config request",
          "[gfx][egl]") {
  using acl::gfx::egl_renderable_es1_as_es2;
  using acl::gfx::kEglOpenGlEs2Bit;
  using acl::gfx::kEglOpenGlEsBit;
  using acl::gfx::kEglRenderableType;
  constexpr int kRedSize = 0x3024;
  constexpr int kEs3Bit = 0x0040;
  // No type named is ES 1 by default: the type is added.
  const int sizes[] = {kRedSize, 8, kEglNone};
  CHECK(egl_renderable_es1_as_es2(sizes) ==
        std::vector<int>{kRedSize, 8, kEglRenderableType, kEglOpenGlEs2Bit,
                         kEglNone});
  CHECK(egl_renderable_es1_as_es2(nullptr) ==
        std::vector<int>{kEglRenderableType, kEglOpenGlEs2Bit, kEglNone});
  // ES 1 named, alone or with another bit, which is kept.
  const int es1[] = {kEglRenderableType, kEglOpenGlEsBit, kRedSize, 8,
                     kEglNone};
  CHECK(egl_renderable_es1_as_es2(es1) ==
        std::vector<int>{kEglRenderableType, kEglOpenGlEs2Bit, kRedSize, 8,
                         kEglNone});
  const int es13[] = {kEglRenderableType, kEglOpenGlEsBit | kEs3Bit, kEglNone};
  CHECK(egl_renderable_es1_as_es2(es13) ==
        std::vector<int>{kEglRenderableType, kEglOpenGlEs2Bit | kEs3Bit,
                         kEglNone});
  // A type without ES 1 is left as asked.
  const int es2[] = {kEglRenderableType, kEglOpenGlEs2Bit, kEglNone};
  CHECK(egl_renderable_es1_as_es2(es2).empty());
  // Not a list: no terminator within a list's length.
  const std::vector<int> endless(400, kRedSize);
  CHECK(egl_renderable_es1_as_es2(endless.data()).empty());
}

TEST_CASE("an ES 1 context request becomes an ES 2 context request",
          "[gfx][egl]") {
  using acl::gfx::egl_context_es1_as_es2;
  using acl::gfx::kEglContextClientVersion;
  constexpr int kPriority = 0x3100;
  constexpr int kHigh = 0x3101;
  // No version named is ES 1 by default: the version is added.
  CHECK(egl_context_es1_as_es2(nullptr) ==
        std::vector<int>{kEglContextClientVersion, 2, kEglNone});
  const int none[] = {kEglNone};
  CHECK(egl_context_es1_as_es2(none) ==
        std::vector<int>{kEglContextClientVersion, 2, kEglNone});
  const int other[] = {kPriority, kHigh, kEglNone};
  CHECK(egl_context_es1_as_es2(other) ==
        std::vector<int>{kPriority, kHigh, kEglContextClientVersion, 2,
                         kEglNone});
  // ES 1 named: the version alone changes.
  const int es1[] = {kEglContextClientVersion, 1, kPriority, kHigh, kEglNone};
  CHECK(egl_context_es1_as_es2(es1) ==
        std::vector<int>{kEglContextClientVersion, 2, kPriority, kHigh,
                         kEglNone});
  // Another version is left as asked.
  const int es2[] = {kEglContextClientVersion, 2, kEglNone};
  CHECK(egl_context_es1_as_es2(es2).empty());
  const int es3[] = {kEglContextClientVersion, 3, kEglNone};
  CHECK(egl_context_es1_as_es2(es3).empty());
  // Not a list: no terminator within a list's length.
  const std::vector<int> endless(400, kPriority);
  CHECK(egl_context_es1_as_es2(endless.data()).empty());
}

TEST_CASE("a multisample request is lowered to what the GPU has",
          "[gfx][egl]") {
  using acl::gfx::egl_samples_asked;
  using acl::gfx::egl_samples_lowered;
  using acl::gfx::kEglSampleBuffers;
  using acl::gfx::kEglSamples;
  constexpr int kRedSize = 0x3024;
  const int eight[] = {kRedSize,    8, kEglSampleBuffers, 1,
                       kEglSamples, 8, kEglNone};
  CHECK(egl_samples_asked(eight) == 8);
  CHECK(egl_samples_lowered(eight, 4) ==
        std::vector<int>{kRedSize, 8, kEglSampleBuffers, 1, kEglSamples, 4,
                         kEglNone});
  // Below two samples there is no multisample buffer to ask for.
  CHECK(egl_samples_lowered(eight, 1) ==
        std::vector<int>{kRedSize, 8, kEglSampleBuffers, 0, kEglSamples, 0,
                         kEglNone});
  // Not asking for more than is offered: left as asked.
  CHECK(egl_samples_lowered(eight, 8).empty());
  const int none[] = {kRedSize, 8, kEglNone};
  CHECK(egl_samples_asked(none) == 0);
  CHECK(egl_samples_lowered(none, 4).empty());
  CHECK(egl_samples_asked(nullptr) == 0);
  CHECK(egl_samples_lowered(nullptr, 4).empty());
  // Not a list: no terminator within a list's length.
  const std::vector<int> endless(400, kRedSize);
  CHECK(egl_samples_lowered(endless.data(), 4).empty());
}

TEST_CASE("a config request is rid of what only Android's EGL knows",
          "[gfx][egl]") {
  using acl::gfx::egl_android_attribs_dropped;
  using acl::gfx::kEglFramebufferTargetAndroid;
  using acl::gfx::kEglRecordableAndroid;
  constexpr int kRedSize = 0x3024;
  const int recordable[] = {kEglSurfaceType,
                            kEglWindowBit,
                            kEglRecordableAndroid,
                            1,
                            kRedSize,
                            8,
                            kEglFramebufferTargetAndroid,
                            1,
                            kEglNone};
  CHECK(
      egl_android_attribs_dropped(recordable) ==
      std::vector<int>{kEglSurfaceType, kEglWindowBit, kRedSize, 8, kEglNone});
  // Nothing else asked for: the default list.
  const int only[] = {kEglRecordableAndroid, 1, kEglNone};
  CHECK(egl_android_attribs_dropped(only) == std::vector<int>{kEglNone});
  // A value that is the same number is no attribute.
  const int value[] = {kRedSize, kEglRecordableAndroid, kEglNone};
  CHECK(egl_android_attribs_dropped(value).empty());
  CHECK(egl_android_attribs_dropped(nullptr).empty());
  std::vector<int> endless(400, kEglRecordableAndroid);
  endless.push_back(kEglNone);
  CHECK(egl_android_attribs_dropped(endless.data()).empty());
}
