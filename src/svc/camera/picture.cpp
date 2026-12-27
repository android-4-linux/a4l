// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; the Android SDK's android.graphics.ImageFormat
// (the layouts of NV21 and YV12). No GPL-3.0 sources.

#include "svc/camera/picture.h"

#include <cstring>

namespace acl::svc::camera {
namespace {

void copy_luma(const Picture& in, std::uint8_t* y, std::size_t stride) {
  for (unsigned r = 0; r < in.height; ++r) {
    const std::uint8_t* s = in.y + r * in.y_stride;
    std::uint8_t* d = y + r * stride;
    if (in.uv != nullptr) {
      std::memcpy(d, s, in.width);
    } else {
      for (unsigned x = 0; x < in.width; ++x)
        d[x] = s[2 * x];
    }
  }
}

// Row `r` of the chroma, Cb,Cr pairs: the camera's own row, or one made in
// `made`. A row is copied out first in either case: a capture buffer may be
// memory the processor reads a byte at a time.
const std::uint8_t* chroma_row(const Picture& in,
                               unsigned r,
                               std::vector<std::uint8_t>* made) {
  made->resize(in.width);
  if (in.uv != nullptr) {
    std::memcpy(made->data(), in.uv + r * in.uv_stride, in.width);
    return made->data();
  }
  const std::uint8_t* a = in.y + 2 * std::size_t{r} * in.y_stride;
  const std::uint8_t* b = a + in.y_stride;
  for (unsigned x = 0; x < in.width; ++x)
    (*made)[x] =
        static_cast<std::uint8_t>((a[2 * x + 1] + b[2 * x + 1] + 1) / 2);
  return made->data();
}

}  // namespace

void to_nv12(const Picture& in,
             std::uint8_t* y,
             std::size_t y_stride,
             std::uint8_t* uv,
             std::size_t uv_stride) {
  copy_luma(in, y, y_stride);
  std::vector<std::uint8_t> row;
  for (unsigned r = 0; r < in.height / 2; ++r)
    std::memcpy(uv + r * uv_stride, chroma_row(in, r, &row), in.width);
}

void to_preview_bytes(const Picture& in,
                      bool yv12,
                      std::vector<std::uint8_t>* out) {
  const std::size_t w = in.width;
  const std::size_t h = in.height;
  std::vector<std::uint8_t> row;
  if (!yv12) {
    out->resize(w * h * 3 / 2);
    copy_luma(in, out->data(), w);
    std::uint8_t* d = out->data() + w * h;
    for (unsigned r = 0; r < h / 2; ++r, d += w) {
      const std::uint8_t* s = chroma_row(in, r, &row);
      for (std::size_t x = 0; x + 1 < w; x += 2) {
        d[x] = s[x + 1];
        d[x + 1] = s[x];
      }
    }
    return;
  }
  const std::size_t ys = (w + 15) / 16 * 16;
  const std::size_t cs = (ys / 2 + 15) / 16 * 16;
  out->assign(ys * h + cs * h, 0);
  copy_luma(in, out->data(), ys);
  std::uint8_t* cr = out->data() + ys * h;
  std::uint8_t* cb = cr + cs * (h / 2);
  for (unsigned r = 0; r < h / 2; ++r, cr += cs, cb += cs) {
    const std::uint8_t* s = chroma_row(in, r, &row);
    for (std::size_t x = 0; x < w / 2; ++x) {
      cb[x] = s[2 * x];
      cr[x] = s[2 * x + 1];
    }
  }
}

}  // namespace acl::svc::camera
