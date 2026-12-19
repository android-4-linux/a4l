// SPDX-License-Identifier: Apache-2.0
// Provenance: EGL_EXT_image_dma_buf_import (EGL_LINUX_DMA_BUF_EXT +
// EGL_DMA_BUF_PLANE0_* + the modifier attribs from
// EGL_EXT_image_dma_buf_import_modifiers), EGL_KHR_image_base
// (EGL_IMAGE_PRESERVED_KHR), Khronos EGL headers, NDK android/hardware_buffer.h
// contract. No GPL-3.0 sources.

#include "gfx/ahardware_buffer.h"

#if ACL_HAVE_GL

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <drm_fourcc.h>

#include "log/log.h"

namespace acl::gfx {
namespace {
constexpr const char* kTag = "gfx.ahb";

// Refcount kept in a side map so `struct AHardwareBuffer` stays a clean ABI
// POD-ish handle (the NDK treats it as opaque). Simpler: hang an atomic count
// next to the handle via a small wrapper.
static_assert(offsetof(AHardwareBuffer, native) == 2 * sizeof(void*));
static_assert(sizeof(void*) != 8 ||
              (offsetof(NativeWindowBuffer, width) == 56 &&
               offsetof(NativeWindowBuffer, usage) == 104 &&
               sizeof(NativeWindowBuffer) == 168));
struct AhbBox {
  AHardwareBuffer pub;
  std::atomic<int> refs{1};
};
AhbBox* box_of(AHardwareBuffer* p) {
  return reinterpret_cast<AhbBox*>(p);
}
}  // namespace

AHardwareBuffer* ahb_create(std::shared_ptr<HardwareBuffer> hb) {
  if (!hb)
    return nullptr;
  auto* box = new AhbBox();
  box->pub.buffer = std::move(hb);
  const auto& f = box->pub.buffer->frame();
  const auto& d = box->pub.buffer->desc();
  box->pub.desc =
      AHardwareBuffer_Desc{d.width, d.height,
                           1,       static_cast<std::uint32_t>(d.format),
                           d.usage, f.planes[0].stride / 4u,
                           0,       0};
  NativeWindowBuffer& n = box->pub.native;
  n.width = static_cast<int>(d.width);
  n.height = static_cast<int>(d.height);
  n.stride = static_cast<int>(box->pub.desc.stride);
  n.format = static_cast<int>(d.format);
  n.usage = d.usage;
  n.layer_count = 1;
  return &box->pub;  // pub is the first member — &pub == box, so box_of()
                     // round-trips
}

AHardwareBuffer* ahb_allocate(const AHardwareBuffer_Desc& desc) {
  std::string err;
  auto hb = HardwareBuffer::allocate(desc.width, desc.height,
                                     static_cast<HbFormat>(desc.format),
                                     desc.usage, &err);
  if (!hb) {
    log::w(kTag, "ahb_allocate {}x{} failed: {}", desc.width, desc.height, err);
    return nullptr;
  }
  return ahb_create(std::move(hb));
}

AHardwareBuffer* ahb_import(const DmabufFrame& frame) {
  std::string err;
  auto hb = HardwareBuffer::import(frame, &err);
  if (!hb) {
    log::w(kTag, "ahb_import {}x{} failed: {}", frame.width, frame.height, err);
    return nullptr;
  }
  return ahb_create(std::move(hb));
}

void ahb_acquire(AHardwareBuffer* ahb) {
  if (ahb == nullptr)
    return;
  const int n = box_of(ahb)->refs.fetch_add(1, std::memory_order_relaxed) + 1;
  if (getenv("ACL_AHB_DIAG") != nullptr)
    log::i(kTag, "acquire {} -> refs={}", (void*)ahb, n);
}

void ahb_release(AHardwareBuffer* ahb) {
  if (ahb == nullptr)
    return;
  const int prev = box_of(ahb)->refs.fetch_sub(1, std::memory_order_acq_rel);
  if (getenv("ACL_AHB_DIAG") != nullptr)
    log::i(kTag, "release {} -> refs={}", (void*)ahb, prev - 1);
  if (prev == 1)
    delete box_of(ahb);
}

void ahb_describe(const AHardwareBuffer* ahb, AHardwareBuffer_Desc* out) {
  if (ahb != nullptr && out != nullptr)
    *out = ahb->desc;
}

void* ahb_lock(AHardwareBuffer* ahb, std::uint32_t* out_stride_bytes) {
  if (ahb == nullptr || !ahb->buffer)
    return nullptr;
  std::string err;
  std::uint32_t stride = 0;
  void* base = ahb->buffer->lock(&stride, &err);
  if (base == nullptr) {
    log::w(kTag, "ahb_lock: lock failed: {}", err);
    return nullptr;
  }
  if (out_stride_bytes != nullptr)
    *out_stride_bytes = stride;  // HardwareBuffer::lock reports bytes
  return base;
}

void ahb_unlock(AHardwareBuffer* ahb) {
  if (ahb != nullptr && ahb->buffer)
    ahb->buffer->unlock();
}

void ahb_fill_color(AHardwareBuffer* ahb, std::uint32_t argb) {
  if (ahb == nullptr || !ahb->buffer)
    return;
  std::string err;
  std::uint32_t stride = 0;
  auto* base = static_cast<std::uint8_t*>(ahb->buffer->lock(&stride, &err));
  if (base == nullptr) {
    log::w(kTag, "ahb_fill_color: lock failed: {}", err);
    return;
  }
  // The buffer fourcc is ABGR8888 (byte order R,G,B,A); lay the argb out that
  // way.
  const std::uint8_t px[4] = {static_cast<std::uint8_t>(argb >> 16),   // R
                              static_cast<std::uint8_t>(argb >> 8),    // G
                              static_cast<std::uint8_t>(argb),         // B
                              static_cast<std::uint8_t>(argb >> 24)};  // A
  const std::uint32_t w = ahb->buffer->desc().width,
                      h = ahb->buffer->desc().height;
  for (std::uint32_t y = 0; y < h; ++y) {
    std::uint8_t* row = base + static_cast<std::size_t>(y) * stride;
    for (std::uint32_t x = 0; x < w; ++x) {
      row[0] = px[0];
      row[1] = px[1];
      row[2] = px[2];
      row[3] = px[3];
      row += 4;
    }
  }
  ahb->buffer->unlock();
}

void* egl_image_from_client_buffer(void* dpy,
                                   const void* client,
                                   const std::int32_t* in_attribs,
                                   EglCreateImageFn real) {
  if (client == nullptr ||
      static_cast<const NativeWindowBuffer*>(client)->magic !=
          NativeWindowBuffer::kMagic)
    return nullptr;
  return egl_image_from_ahb(
      dpy,
      reinterpret_cast<const AHardwareBuffer*>(
          static_cast<const char*>(client) - offsetof(AHardwareBuffer, native)),
      in_attribs, real);
}

void* egl_image_from_ahb(void* dpy,
                         const AHardwareBuffer* ahb,
                         const std::int32_t* in_attribs,
                         EglCreateImageFn real) {
  if (ahb == nullptr || real == nullptr || !ahb->buffer)
    return nullptr;
  const DmabufFrame& f = ahb->buffer->frame();

  // Carry EGL_IMAGE_PRESERVED_KHR through if the engine asked for it.
  EGLint preserved = EGL_FALSE;
  for (const std::int32_t* a = in_attribs; a != nullptr && *a != EGL_NONE;
       a += 2)
    if (a[0] == EGL_IMAGE_PRESERVED_KHR)
      preserved = a[1];

  // The whole buffer; a decoder's picture may start inside it.
  std::vector<EGLint> attrs = {
      EGL_WIDTH,
      static_cast<EGLint>(f.buffer_width()),
      EGL_HEIGHT,
      static_cast<EGLint>(f.buffer_height()),
      EGL_LINUX_DRM_FOURCC_EXT,
      static_cast<EGLint>(f.drm_format),
  };
  // Emit per-plane attribs for EVERY plane, not just plane 0: multi-plane YUV
  // (NV12=2, I420=3 — the hardware-decode output format) must import all planes
  // so Mesa's samplerExternalOES does YUV->RGB with NO CPU convert (zero copy).
  // Single-plane RGBA is just plane_count==1. The planes usually share f.fd
  // (one dma-buf object at distinct offsets — the VAAPI/V4L2-M2M NV12 layout);
  // a decoder that keeps them in separate buffers names each plane's own
  // (plane_fd). Each carries its own offset/pitch and the frame's modifier.
  struct PlaneEnums {
    EGLint fd, offset, pitch, mod_lo, mod_hi;
  };
  static const PlaneEnums kPlane[DmabufFrame::kMaxPlanes] = {
      {EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE0_OFFSET_EXT,
       EGL_DMA_BUF_PLANE0_PITCH_EXT, EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT,
       EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT},
      {EGL_DMA_BUF_PLANE1_FD_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT,
       EGL_DMA_BUF_PLANE1_PITCH_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT,
       EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT},
      {EGL_DMA_BUF_PLANE2_FD_EXT, EGL_DMA_BUF_PLANE2_OFFSET_EXT,
       EGL_DMA_BUF_PLANE2_PITCH_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT,
       EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT},
      {EGL_DMA_BUF_PLANE3_FD_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT,
       EGL_DMA_BUF_PLANE3_PITCH_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT,
       EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT},
  };
  const bool tiled = f.modifier != DRM_FORMAT_MOD_INVALID &&
                     f.modifier != DRM_FORMAT_MOD_LINEAR;
  std::uint32_t np =
      f.plane_count < 1
          ? 1
          : (f.plane_count > DmabufFrame::kMaxPlanes ? DmabufFrame::kMaxPlanes
                                                     : f.plane_count);
  for (std::uint32_t i = 0; i < np; ++i) {
    attrs.push_back(kPlane[i].fd);
    attrs.push_back(f.plane_fd(i));
    attrs.push_back(kPlane[i].offset);
    attrs.push_back(static_cast<EGLint>(f.planes[i].offset));
    attrs.push_back(kPlane[i].pitch);
    attrs.push_back(static_cast<EGLint>(f.planes[i].stride));
    if (tiled) {  // modifier per plane (the modifiers extension requires it on
                  // each)
      attrs.push_back(kPlane[i].mod_lo);
      attrs.push_back(static_cast<EGLint>(f.modifier & 0xffffffffu));
      attrs.push_back(kPlane[i].mod_hi);
      attrs.push_back(static_cast<EGLint>(f.modifier >> 32));
    }
  }
  // For YUV, which matrix and range the sampler converts with. Without the
  // hints a driver takes its own default (Mesa: BT.601, narrow range), so a
  // stream made with BT.709 came out in the wrong colors. Both hints are
  // part of EGL_EXT_image_dma_buf_import itself, so any driver that takes
  // this image takes them.
  if (f.drm_format == DRM_FORMAT_NV12 || f.drm_format == DRM_FORMAT_P010 ||
      f.drm_format == DRM_FORMAT_YUV420) {
    const VideoColor c = video_color(f);
    attrs.push_back(EGL_YUV_COLOR_SPACE_HINT_EXT);
    attrs.push_back(c.matrix == YuvMatrix::Bt709    ? EGL_ITU_REC709_EXT
                    : c.matrix == YuvMatrix::Bt2020 ? EGL_ITU_REC2020_EXT
                                                    : EGL_ITU_REC601_EXT);
    attrs.push_back(EGL_SAMPLE_RANGE_HINT_EXT);
    attrs.push_back(c.full_range ? EGL_YUV_FULL_RANGE_EXT
                                 : EGL_YUV_NARROW_RANGE_EXT);
  }
  attrs.push_back(EGL_IMAGE_PRESERVED_KHR);
  attrs.push_back(preserved);
  attrs.push_back(EGL_NONE);

  void* img =
      real(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attrs.data());
  if (getenv("ACL_IR_DIAG") != nullptr ||
      (img == nullptr && getenv("ACL_GL_DIAG") != nullptr))
    log::i(kTag, "egl_image_from_ahb: {} (fourcc={:#x} fd={})",
           img != nullptr ? "ok" : "FAILED", f.drm_format, f.fd);
  return img;
}

}  // namespace acl::gfx

#endif  // ACL_HAVE_GL
