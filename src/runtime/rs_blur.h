// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code. The weights follow what the Android SDK
// documents of ScriptIntrinsicBlur (a Gaussian blur, radius 0 < r <= 25) and
// the CPU intrinsic of AOSP's frameworks/rs (cpu_ref/rsCpuIntrinsicBlur.cpp,
// Apache-2.0): sigma = 0.4 r + 0.6, ceil(r) taps on each side, normalized.
// No GPL-3.0 sources.
//
// The pixel work of a4l's ScriptIntrinsicBlur (renderscript_jni.cpp): a
// separable Gaussian blur of 8-bit pixels of one or four channels, the edge
// pixels repeated past the image's edges.
#ifndef ACL_RUNTIME_RS_BLUR_H_
#define ACL_RUNTIME_RS_BLUR_H_

#include <cstddef>
#include <cstdint>
#include <vector>

namespace acl::runtime {

// The kernel for `radius`: 2 * ceil(radius) + 1 weights that sum to 1, the
// middle one at index ceil(radius). Empty for a radius outside (0, 25].
std::vector<float> rs_blur_weights(float radius);

// Blur `in` into `out`, both `width` x `height` pixels of `channels` bytes (1
// or 4), rows packed. False (and `out` untouched) where a size or the radius is
// out of range, or the two are the same buffer.
bool rs_blur(const std::uint8_t* in,
             std::uint8_t* out,
             int width,
             int height,
             int channels,
             float radius);

}  // namespace acl::runtime

#endif  // ACL_RUNTIME_RS_BLUR_H_
