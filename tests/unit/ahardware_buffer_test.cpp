// SPDX-License-Identifier: Apache-2.0
// Provenance: original test; AOSP libs/nativebase nativebase/nativebase.h
// (Apache-2.0, the layout of ANativeWindowBuffer), EGL_EXT_image_dma_buf_import
// (Khronos). No GPL-3.0 sources.
//
// An AHardwareBuffer as an app's EGL sees it: an ANativeWindowBuffer two
// pointers in, which ANGLE reads and hands to eglCreateImageKHR.

#include "gfx/ahardware_buffer.h"

#if ACL_HAVE_GL

#include <sys/mman.h>
#include <unistd.h>

#include <cstdint>
#include <cstring>

#include <EGL/egl.h>
#include <EGL/eglext.h>

#include <catch2/catch_test_macros.hpp>

namespace {

int g_calls = 0;
unsigned g_target = 0;
int g_width = 0;

void* fake_create_image(void*,
                        void*,
                        unsigned target,
                        void*,
                        const std::int32_t* attribs) {
  ++g_calls;
  g_target = target;
  for (const std::int32_t* a = attribs; *a != EGL_NONE; a += 2)
    if (a[0] == EGL_WIDTH)
      g_width = a[1];
  return &g_calls;
}

int int_at(const char* p, std::size_t offset) {
  int v = 0;
  std::memcpy(&v, p + offset, sizeof v);
  return v;
}

}  // namespace

TEST_CASE("an AHardwareBuffer has an ANativeWindowBuffer two pointers in",
          "[ahb]") {
  acl::gfx::DmabufFrame frame;
  frame.fd = memfd_create("ahb", MFD_CLOEXEC);
  REQUIRE(frame.fd >= 0);
  frame.width = 640;
  frame.height = 360;
  frame.drm_format = 0x34324258;  // DRM_FORMAT_XBGR8888
  frame.plane_count = 1;
  frame.planes[0].stride = 2560;
  AHardwareBuffer* ahb = acl::gfx::ahb_import(frame);
  REQUIRE(ahb != nullptr);

  const char* client = reinterpret_cast<const char*>(ahb) + 2 * sizeof(void*);
  if (sizeof(void*) == 8) {
    CHECK(int_at(client, 0) == 0x5f626672);  // common.magic
    CHECK(int_at(client, 4) == 168);         // common.version
    CHECK(int_at(client, 56) == 640);        // width
    CHECK(int_at(client, 60) == 360);        // height
    CHECK(int_at(client, 64) == 640);        // stride, in pixels
    CHECK(int_at(client, 68) == 1);          // format: R8G8B8A8_UNORM
    CHECK(int_at(client, 80) == 1);          // layerCount
  }

  g_calls = 0;
  CHECK(acl::gfx::egl_image_from_client_buffer(nullptr, client, nullptr,
                                               &fake_create_image) == &g_calls);
  CHECK(g_calls == 1);
  CHECK(g_target == EGL_LINUX_DMA_BUF_EXT);
  CHECK(g_width == 640);

  // Not a client buffer: the AHardwareBuffer itself, and nothing.
  CHECK(acl::gfx::egl_image_from_client_buffer(nullptr, ahb, nullptr,
                                               &fake_create_image) == nullptr);
  CHECK(acl::gfx::egl_image_from_client_buffer(nullptr, nullptr, nullptr,
                                               &fake_create_image) == nullptr);
  CHECK(g_calls == 1);
  acl::gfx::ahb_release(ahb);
}

#endif  // ACL_HAVE_GL
