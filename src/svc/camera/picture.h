// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; the Android SDK's android.graphics.ImageFormat
// (the layouts of NV21 and YV12). No GPL-3.0 sources.
//
// A camera's picture in memory, and the bytes an app's PreviewCallback is
// given for it.
#ifndef ACL_SVC_CAMERA_PICTURE_H
#define ACL_SVC_CAMERA_PICTURE_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace acl::svc::camera {

// NV12 (`uv` set: interleaved Cb,Cr at half size) or YUYV (`uv` null, `y` the
// packed rows). Width and height are even. Strides are in bytes.
struct Picture {
  unsigned width = 0, height = 0;
  const std::uint8_t* y = nullptr;
  std::size_t y_stride = 0;
  const std::uint8_t* uv = nullptr;
  std::size_t uv_stride = 0;
};

// The picture as NV12 at `y` and `uv`. A YUYV one's chroma is the mean of the
// two rows it covers.
void to_nv12(const Picture& in,
             std::uint8_t* y,
             std::size_t y_stride,
             std::uint8_t* uv,
             std::size_t uv_stride);

// The bytes of ImageFormat.NV21 (luma, then Cr,Cb pairs) for `in`, or of
// ImageFormat.YV12 (luma, Cr, Cb, rows padded to 16 bytes) with `yv12`.
void to_preview_bytes(const Picture& in,
                      bool yv12,
                      std::vector<std::uint8_t>* out);

// The picture as R, G, B, 255 bytes, width x height of them without padding.
// `matrix` is 1 (BT.709), 9 (BT.2020) or anything else for BT.601, as
// gfx::DmabufFrame::yuv_matrix has it.
void to_rgba(const Picture& in,
             int matrix,
             bool full_range,
             std::vector<std::uint8_t>* out);

}  // namespace acl::svc::camera

#endif  // ACL_SVC_CAMERA_PICTURE_H
