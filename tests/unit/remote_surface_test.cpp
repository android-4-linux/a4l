// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l tests. No GPL-3.0 sources.
//
// runtime/remote_surface: a Surface another process draws into (#571). The
// test is the other process, over the socket a Parcel would carry, so it can
// send what no a4l process sends. Drawing for real, between two processes and
// onto a screen, is the integration test remote-surface.
#include "acl_config.h"

#if ACL_HAVE_GL

#include <fcntl.h>
#include <linux/udmabuf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "ipc/ipc.h"
#include "runtime/remote_surface.h"
#include "wm/split_validate.h"

namespace ipc = acl::ipc;
namespace rt = acl::runtime;

namespace {

constexpr std::uint32_t kXrgb8888 = 0x34325258;
constexpr std::int64_t kHandle = 0x1234;

// A dma-buf of one page times `pages`, or -1 where this user may make none.
int real_dmabuf(std::size_t pages) {
  const std::size_t bytes = pages * 4096;
  const int dev = ::open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
  if (dev < 0)
    return -1;
  const int mem = ::memfd_create("a4l-test", MFD_CLOEXEC | MFD_ALLOW_SEALING);
  int out = -1;
  if (mem >= 0 && ::ftruncate(mem, static_cast<off_t>(bytes)) == 0 &&
      ::fcntl(mem, F_ADD_SEALS, F_SEAL_SHRINK) == 0) {
    udmabuf_create c{};
    c.memfd = static_cast<std::uint32_t>(mem);
    c.flags = UDMABUF_FLAGS_CLOEXEC;
    c.size = bytes;
    out = ::ioctl(dev, UDMABUF_CREATE, &c);
  }
  if (mem >= 0)
    ::close(mem);
  ::close(dev);
  return out;
}

// How long a wait for what must happen may take. A machine at load 50 missed
// 2 s; a wait returns as soon as what it waits for is there.
constexpr int kPatience = 10000;

bool within(int ms, const std::function<bool()>& done) {
  const auto until =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (!done()) {
    if (std::chrono::steady_clock::now() > until)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return true;
}

// The owner's plane, with a sink that keeps what it is shown.
struct Owner {
  std::mutex mu;
  std::vector<std::shared_ptr<void>> held;
  std::atomic<int> shown{0};
  std::atomic<int> hidden{0};
  std::atomic<std::uint32_t> last_w{0};

  explicit Owner(int w = 64, int h = 32) {
    rt::PlaneSink sink;
    sink.show = [this](const acl::gfx::DmabufFrame& f) {
      std::lock_guard<std::mutex> lk(mu);
      held.push_back(f.hold);
      last_w = f.width;
      ++shown;
    };
    sink.hide = [this] { ++hidden; };
    rt::plane_surface_begin(kHandle, w, h, 16'666'667, {}, std::move(sink));
  }
  ~Owner() { rt::plane_surface_end(0); }
  void release_all() {
    std::lock_guard<std::mutex> lk(mu);
    held.clear();
  }
};

ipc::Message frame(std::uint32_t id, std::uint32_t w = 64) {
  ipc::Message m;
  m.type = ipc::MsgType::PresentFrame;
  m.present.buffer_id = id;
  m.present.w = w;
  m.present.h = 32;
  m.present.stride = w * 4;
  m.present.drm_format = kXrgb8888;
  m.present.plane_count = 1;
  return m;
}

// The next message of `type`; what comes before it is dropped.
bool next(ipc::Channel& c,
          ipc::MsgType type,
          ipc::Received* out,
          int ms = kPatience) {
  return within(ms, [&] {
    while (c.recv(*out, /*nonblock=*/true))
      if (out->msg.type == type)
        return true;
    return false;
  });
}
bool cut_off(ipc::Channel& c) {
  ipc::Received r;
  return within(kPatience, [&] {
    while (c.recv(r, /*nonblock=*/true)) {
    }
    return errno != EAGAIN && errno != EWOULDBLOCK;
  });
}

ipc::Channel producer() {
  return ipc::Channel(rt::plane_surface_export(kHandle));
}

}  // namespace

TEST_CASE("remote surface: what a producer is told", "[remote_surface]") {
  Owner owner;
  CHECK(rt::plane_surface_export(kHandle + 1) == -1);
  CHECK(rt::plane_surface_export(0) == -1);

  ipc::Channel c = producer();
  REQUIRE(c.valid());
  ipc::Received r;
  REQUIRE(c.recv(r, true));  // all three are there at once
  CHECK(r.msg.type == ipc::MsgType::SurfaceReady);
  REQUIRE(c.recv(r, true));
  REQUIRE(r.msg.type == ipc::MsgType::SurfaceResize);
  CHECK(r.msg.surface.w == 64);
  CHECK(r.msg.surface.h == 32);
  REQUIRE(c.recv(r, true));
  CHECK(r.msg.type == ipc::MsgType::PresentState);

  rt::plane_surface_resize(64, 32);  // the size it has: nothing is sent
  CHECK_FALSE(c.recv(r, true));
  rt::plane_surface_resize(80, 40);
  REQUIRE(c.recv(r, true));
  CHECK(r.msg.surface.w == 80);

  rt::plane_surface_end(kHandle + 1);  // another view's
  CHECK_FALSE(c.recv(r, true));
  CHECK((errno == EAGAIN || errno == EWOULDBLOCK));
  rt::plane_surface_end(kHandle);
  CHECK(cut_off(c));
  CHECK(rt::plane_surface_export(kHandle) == -1);
  CHECK(owner.hidden == 0);  // nothing had been drawn
}

TEST_CASE("remote surface: a producer that sends something else is cut off",
          "[remote_surface]") {
  Owner owner;
  {
    ipc::Channel c = producer();
    ipc::Message m;
    m.type = ipc::MsgType::SurfaceResize;  // the owner's to say
    m.surface.w = m.surface.h = 4096;
    REQUIRE(c.send(m));
    CHECK(cut_off(c));
  }
  {
    ipc::Channel c = producer();
    REQUIRE(c.send(frame(0)));  // no descriptor
    CHECK(cut_off(c));
  }
  {
    ipc::Channel c = producer();
    const int mem = ::memfd_create("not-a-dmabuf", MFD_CLOEXEC);
    REQUIRE(::ftruncate(mem, 1 << 20) == 0);
    REQUIRE(c.send(frame(0), {}, mem));
    CHECK(cut_off(c));
    REQUIRE(c.native_handle() >= 0);
    ::close(mem);
  }
  CHECK(owner.shown == 0);
  // The view's Surface is as good as before for the next one.
  ipc::Channel c = producer();
  ipc::Received r;
  CHECK(next(c, ipc::MsgType::PresentState, &r));
}

TEST_CASE("remote surface: producers at once are limited", "[remote_surface]") {
  Owner owner;
  std::vector<ipc::Channel> all;
  // A producer the test before closed may still hold its place for a moment.
  CHECK(within(kPatience, [&all] {
    while (all.size() < 16) {
      ipc::Channel c = producer();
      if (!c.valid())
        return false;
      all.push_back(std::move(c));
    }
    return true;
  }));
  CHECK(all.size() == 16);
  CHECK_FALSE(producer().valid());
  all.clear();  // closed: their places come back
  CHECK(within(kPatience, [] { return producer().valid(); }));
}

TEST_CASE("remote surface: a producer that does not read is not waited for",
          "[remote_surface]") {
  Owner owner;
  ipc::Channel c = producer();
  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < 20000; ++i)
    rt::plane_surface_resize(100 + i % 7, 100);
  CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
  CHECK(cut_off(c));
}

TEST_CASE("remote surface: frames and their release", "[remote_surface]") {
  const int buf = real_dmabuf(4);
  if (buf < 0)
    SKIP("no /dev/udmabuf for this user");
  Owner owner;
  ipc::Received r;

  SECTION("a buffer goes back when its last user lets go") {
    ipc::Channel c = producer();
    REQUIRE(c.send(frame(2), {}, buf));
    REQUIRE(within(kPatience, [&] { return owner.shown == 1; }));
    CHECK_FALSE(next(c, ipc::MsgType::FrameReleased, &r, 2000));
    owner.release_all();
    REQUIRE(next(c, ipc::MsgType::FrameReleased, &r));
    CHECK(r.msg.released.buffer_id == 2);
    // A frame of the size before a resize is shown.
    rt::plane_surface_resize(200, 100);
    REQUIRE(c.send(frame(1, 48), {}, buf));
    CHECK(within(kPatience, [&] { return owner.last_w == 48; }));
    rt::plane_surface_end(kHandle);
    CHECK(owner.hidden == 1);
    CHECK(cut_off(c));
  }
  SECTION("more than it may have out, and it is cut off") {
    ipc::Channel c = producer();
    for (std::uint32_t i = 0; i < 12; ++i)
      if (!c.send(frame(i % 4), {}, buf))
        break;
    CHECK(cut_off(c));
    CHECK(owner.shown == 8);
  }
  SECTION("a frame larger than its buffer is refused") {
    ipc::Channel c = producer();
    REQUIRE(c.send(frame(0, 4096), {}, buf));
    CHECK(cut_off(c));
    CHECK(owner.shown == 0);
  }
  SECTION("only the newest producer draws") {
    ipc::Channel old = producer();
    REQUIRE(old.send(frame(0), {}, buf));
    REQUIRE(within(kPatience, [&] { return owner.shown == 1; }));
    ipc::Channel now = producer();
    REQUIRE(now.send(frame(0, 48), {}, buf));
    REQUIRE(within(kPatience, [&] { return owner.shown == 2; }));
    REQUIRE(old.send(frame(3), {}, buf));
    REQUIRE(next(old, ipc::MsgType::FrameReleased, &r));
    CHECK(r.msg.released.buffer_id == 3);  // back, unseen
    CHECK(owner.shown == 2);
    CHECK(owner.last_w == 48);
  }
  SECTION("no frame is shown once the surface has ended") {
    ipc::Channel c = producer();
    std::atomic<bool> stop{false};
    std::thread sender([&] {
      for (std::uint32_t i = 0; !stop && c.send(frame(i % 4), {}, buf); ++i)
        owner.release_all();
    });
    within(2000, [&] { return owner.shown > 20; });  // a while, not a must
    rt::plane_surface_end(kHandle);
    const int at_end = owner.shown;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(owner.shown == at_end);
    stop = true;
    sender.join();
  }
  ::close(buf);
}

TEST_CASE("remote surface: the producer's side", "[remote_surface]") {
  Owner owner;
  const auto window =
      rt::remote_surface_adopt(rt::plane_surface_export(kHandle));
  REQUIRE(window != 0);
  const auto* p = reinterpret_cast<const void*>(window);
  CHECK(rt::remote_surface_is(p));
  CHECK_FALSE(rt::remote_surface_is(nullptr));
  CHECK_FALSE(rt::remote_surface_is(&owner));
  int w = 0, h = 0;
  REQUIRE(rt::remote_surface_size(p, &w, &h));
  CHECK(w == 64);
  CHECK(h == 32);
  rt::plane_surface_resize(90, 45);
  CHECK(within(kPatience, [&] {
    return rt::remote_surface_size(p, &w, &h) && w == 90 && h == 45;
  }));
  CHECK_FALSE(rt::remote_surface_is_egl(p));
  CHECK_FALSE(rt::remote_surface_swap(nullptr, nullptr));
  rt::plane_surface_end(kHandle);
  // Ended, it is still known for what it was: an app may hold the pointer.
  CHECK(rt::remote_surface_is(p));

  // What is not an owner's end is refused, and closed.
  CHECK(rt::remote_surface_adopt(-1) == 0);
  CHECK(rt::remote_surface_adopt(::open("/dev/null", O_RDWR | O_CLOEXEC)) == 0);
  auto [a, b] = ipc::Channel::make_pair();
  CHECK(rt::remote_surface_adopt(::dup(b.native_handle())) == 0);  // silent
  ipc::Message m;
  m.type = ipc::MsgType::SurfaceReady;
  m.surface_ready.modifier_count = 1000000;  // and sends none
  REQUIRE(a.send(m));
  CHECK(rt::remote_surface_adopt(::dup(b.native_handle())) == 0);
}

TEST_CASE("remote surface: passed on", "[remote_surface]") {
  Owner owner;
  const auto first =
      rt::remote_surface_adopt(rt::plane_surface_export(kHandle));
  REQUIRE(first != 0);
  const auto* p = reinterpret_cast<const void*>(first);
  // Sizes it did not read are not the next holder's.
  for (int i = 1; i < 50; ++i)
    rt::plane_surface_resize(64 + i, 32);
  const int fd = rt::remote_surface_forward(p);
  REQUIRE(fd >= 0);
  CHECK(rt::remote_surface_forward(p) == -1);  // it has only one end to give
  CHECK(rt::remote_surface_forward(&owner) == -1);
  const auto second = rt::remote_surface_adopt(fd);
  REQUIRE(second != 0);
  CHECK(second != first);
  const auto* q = reinterpret_cast<const void*>(second);
  int w = 0, h = 0;
  CHECK(within(kPatience, [&] {
    return rt::remote_surface_size(q, &w, &h) && w == 113 && h == 32;
  }));
  rt::plane_surface_resize(90, 45);
  CHECK(within(kPatience, [&] {
    return rt::remote_surface_size(q, &w, &h) && w == 90 && h == 45;
  }));
  CHECK(rt::remote_surface_video_open(q) == nullptr);  // not for video
  // Not for ever.
  std::int64_t at = second;
  int times = 0;
  while (at != 0 && times < 100) {
    ++times;
    at = rt::remote_surface_adopt(
        rt::remote_surface_forward(reinterpret_cast<const void*>(at)));
  }
  CHECK(times == 16);
}

TEST_CASE("remote surface: video for a SurfaceTexture", "[remote_surface]") {
  const int buf = real_dmabuf(4);
  if (buf < 0)
    SKIP("no /dev/udmabuf for this user");
  struct Shown {
    std::mutex mu;
    std::vector<std::shared_ptr<void>> held;
    std::atomic<int> frames{0};
    std::atomic<std::int64_t> at{0};
    std::atomic<std::uint32_t> crop_y{0};
    void release_all() {
      std::lock_guard<std::mutex> lk(mu);
      held.clear();
    }
  };
  // Kept by the owner's callback too: a frame still on its way when a
  // section ends is counted there, not in the next section's count, which
  // has the same place on the stack.
  const auto kept = std::make_shared<Shown>();
  Shown& shown = *kept;
  const auto make = [kept] {
    return rt::texture_surface_export(
        [kept](const acl::gfx::DmabufFrame& f, std::int64_t ts) {
          std::lock_guard<std::mutex> lk(kept->mu);
          kept->held.push_back(f.hold);
          kept->at = ts;
          kept->crop_y = f.crop_y;
          ++kept->frames;
        });
  };
  acl::gfx::DmabufFrame f;
  f.fd = buf;
  f.width = 64;
  f.height = 32;
  f.crop_y = 2;
  f.drm_format = 0x3231564e;  // NV12
  f.plane_count = 2;
  f.planes[0].stride = 64;
  f.planes[1].stride = 64;
  f.planes[1].offset = 64 * 34;

  SECTION("frames, their time and their release, after being passed on") {
    const auto page = rt::remote_surface_adopt(make());
    REQUIRE(page != 0);
    const auto media = rt::remote_surface_adopt(
        rt::remote_surface_forward(reinterpret_cast<const void*>(page)));
    REQUIRE(media != 0);
    const auto* p = reinterpret_cast<const void*>(media);
    auto codec = rt::remote_surface_video_open(p);
    REQUIRE(codec != nullptr);
    CHECK(rt::remote_surface_forward(p) == -1);  // in use
    auto hold = std::make_shared<int>(1);
    f.hold = hold;
    REQUIRE(rt::remote_surface_video_send(p, f, 12345678901));
    f.hold.reset();
    REQUIRE(within(kPatience, [&] { return shown.frames == 1; }));
    CHECK(shown.at == 12345678901);
    CHECK(shown.crop_y == 2);
    CHECK(hold.use_count() == 2);
    shown.release_all();
    CHECK(within(kPatience, [&] { return hold.use_count() == 1; }));
    // An owner that keeps every frame is sent no more than it may have.
    f.hold = hold;
    int sent = 0;
    while (sent < 20 && rt::remote_surface_video_send(p, f, sent))
      ++sent;
    f.hold.reset();
    CHECK(sent == 7);
    REQUIRE(within(kPatience, [&] { return shown.frames == 8; }));
    shown.release_all();
    CHECK(within(kPatience, [&] { return hold.use_count() == 1; }));
    CHECK(rt::remote_surface_video_send(p, f, 1));
    // The app lets go of the Surface while a codec still has it.
    rt::remote_surface_released(p);
    CHECK(rt::remote_surface_video_send(p, f, 2));
    codec.reset();
    CHECK(within(kPatience,
                 [&] { return !rt::remote_surface_video_send(p, f, 3); }));
    shown.release_all();
  }
  SECTION("what is no frame is cut off") {
    ipc::Channel c(make());
    ipc::Message m;
    int second = -1;
    REQUIRE(acl::wm::video_message(f, &m, &second));
    const std::int64_t ts = 1;
    const auto extra = std::as_bytes(std::span(&ts, 1));
    SECTION("no timestamp") {
      REQUIRE(c.send(m, {}, buf));
    }
    SECTION("larger than its buffer") {
      m.extra_len = sizeof(ts);
      m.video.h = 4096;
      REQUIRE(c.send(m, extra, buf));
    }
    SECTION("no buffer") {
      m.extra_len = sizeof(ts);
      REQUIRE(c.send(m, extra));
    }
    SECTION("a window's frame") {
      REQUIRE(c.send(frame(0), {}, buf));
    }
    CHECK(cut_off(c));
    CHECK(shown.frames == 0);
  }
  SECTION("the plane's end does not end it") {
    ipc::Channel c(make());
    {
      Owner owner;
      ipc::Channel plane = producer();
      rt::plane_surface_end(kHandle);
      CHECK(cut_off(plane));
    }
    ipc::Message again;
    again.type = ipc::MsgType::SurfaceReady;
    ipc::Received r;
    REQUIRE(next(c, ipc::MsgType::SurfaceReady, &r));
    REQUIRE(c.send(again));
    CHECK(next(c, ipc::MsgType::SurfaceReady, &r));
  }
  ::close(buf);
}

#endif  // ACL_HAVE_GL
