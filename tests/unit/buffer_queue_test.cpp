// SPDX-License-Identifier: Apache-2.0
// Provenance: original test. No GPL-3.0 sources.
//
// The frames an engine draws into an ImageReader: the queue tells the engine
// once for each that it may draw into the buffer again, and not while the
// app's Image has it.

#include "gfx/ahardware_buffer.h"

#if ACL_HAVE_GL

#include "gfx/buffer_queue.h"

#include <sys/mman.h>
#include <unistd.h>

#include <array>
#include <memory>
#include <string>

#include <catch2/catch_test_macros.hpp>

using acl::gfx::BufferQueue;

namespace {

AHardwareBuffer* frame() {
  acl::gfx::DmabufFrame f;
  f.fd = memfd_create("frame", MFD_CLOEXEC);
  REQUIRE(f.fd >= 0);
  f.width = 64;
  f.height = 48;
  f.drm_format = 0x34324241;  // DRM_FORMAT_ABGR8888
  f.plane_count = 1;
  f.planes[0].stride = 256;
  AHardwareBuffer* ahb = acl::gfx::ahb_import(f);
  REQUIRE(ahb != nullptr);
  return ahb;
}

// The queue's own buffers come from the GPU; a CI machine has none.
std::unique_ptr<BufferQueue> queue() {
  if (::access("/dev/dri/renderD128", R_OK | W_OK) != 0)
    SKIP("no GPU to allocate from here");
  std::string error;
  auto q = BufferQueue::create(64, 48, /*R8G8B8A8_UNORM*/ 1, 0x300, 3, &error);
  REQUIRE(q != nullptr);
  return q;
}

}  // namespace

TEST_CASE("a frame is done when its Image is closed", "[bufferqueue]") {
  auto q = queue();
  int done = 0;
  AHardwareBuffer* f = frame();
  q->queue_imported(f, [&] { ++done; });
  CHECK(q->acquire_latest() == f);
  CHECK(done == 0);
  CHECK(q->acquire_latest() == nullptr);
  CHECK(done == 0);
  q->release(f);
  CHECK(done == 1);
  q.reset();
  CHECK(done == 1);
}

TEST_CASE("a frame no one took is done as the next is queued",
          "[bufferqueue]") {
  auto q = queue();
  std::array<int, 3> done{};
  AHardwareBuffer* held = frame();
  q->queue_imported(held, [&] { ++done[0]; });
  REQUIRE(q->acquire_latest() == held);
  q->queue_imported(frame(), [&] { ++done[1]; });
  AHardwareBuffer* last = frame();
  q->queue_imported(last, [&] { ++done[2]; });
  // Not the one the app has.
  CHECK(done == std::array<int, 3>{0, 1, 0});
  CHECK(q->acquire_latest() == last);
  q->release(held);
  CHECK(done == std::array<int, 3>{1, 1, 0});
  q->release(last);
  CHECK(done == std::array<int, 3>{1, 1, 1});
}

TEST_CASE("a decoder's frames wait for the consumer", "[bufferqueue]") {
  auto q = queue();
  AHardwareBuffer* first = frame();
  q->queue_imported(first);
  int done = 0;
  q->queue_imported(frame(), [&] { ++done; });
  // The first has no one to tell, and is not dropped before it is looked for.
  AHardwareBuffer* last = frame();
  q->queue_imported(last);
  CHECK(done == 0);
  CHECK(q->acquire_latest() == last);
  CHECK(done == 1);
  q->release(last);
}

TEST_CASE("frames the queue still has are done as it goes", "[bufferqueue]") {
  auto q = queue();
  int held = 0;
  int ready = 0;
  AHardwareBuffer* f = frame();
  q->queue_imported(f, [&] { ++held; });
  REQUIRE(q->acquire_latest() == f);
  q->queue_imported(frame(), [&] { ++ready; });
  q.reset();
  CHECK(held == 1);
  CHECK(ready == 1);
}

#endif  // ACL_HAVE_GL
