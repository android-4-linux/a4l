// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test. No GPL-3.0 sources.
//
// media::hold_until_read: a decoder's buffer goes back at once when nobody
// reads it, when the read ends otherwise, and after a limit when it does not
// end; and letting go of a frame never waits. A full pipe stands in for a
// buffer that is being read: it is not ready for POLLOUT until it is emptied.

#include <catch2/catch_test_macros.hpp>

#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <thread>

#include "gfx/dmabuf_frame.h"
#include "media/read_hold.h"

using acl::gfx::DmabufFrame;
using acl::media::hold_until_read;
using Clock = std::chrono::steady_clock;

namespace {

struct Pipe {
  int fd[2] = {-1, -1};
  Pipe() { REQUIRE(::pipe2(fd, O_NONBLOCK | O_CLOEXEC) == 0); }
  ~Pipe() {
    ::close(fd[0]);
    ::close(fd[1]);
  }
  Pipe(const Pipe&) = delete;
  Pipe& operator=(const Pipe&) = delete;
  void fill() {
    const std::array<char, 4096> b{};
    while (::write(fd[1], b.data(), b.size()) > 0) {
    }
  }
  void drain() {
    std::array<char, 4096> b{};
    while (::read(fd[0], b.data(), b.size()) > 0) {
    }
  }
};

std::shared_ptr<void> flag(std::atomic<bool>& gone) {
  return {&gone, [&gone](void*) { gone = true; }};
}

bool eventually(int ms, const std::function<bool()>& done) {
  const auto until = Clock::now() + std::chrono::milliseconds(ms);
  while (!done()) {
    if (Clock::now() > until)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return true;
}

}  // namespace

TEST_CASE("a buffer nobody reads goes back at once", "[read_hold]") {
  Pipe p;
  std::atomic<bool> gone{false};
  DmabufFrame f;
  f.fd = p.fd[1];
  f.hold = hold_until_read(f, flag(gone));
  DmabufFrame copy = f;
  f.hold.reset();
  CHECK_FALSE(gone);  // the copy has it
  copy.hold.reset();
  CHECK(gone);
}

TEST_CASE("a buffer that is read goes back when the read ends", "[read_hold]") {
  Pipe luma, chroma;
  chroma.fill();
  std::atomic<bool> gone{false};
  DmabufFrame f;
  f.fd = luma.fd[1];
  f.planes[1].fd = chroma.fd[1];
  f.hold = hold_until_read(f, flag(gone));
  const auto t = Clock::now();
  f.hold.reset();
  CHECK(Clock::now() - t < std::chrono::milliseconds(50));  // did not wait
  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  CHECK_FALSE(gone);
  chroma.drain();
  CHECK(eventually(100, [&] { return gone.load(); }));
}

TEST_CASE("a read that does not end is not waited for without end",
          "[read_hold]") {
  Pipe p;
  p.fill();
  std::atomic<bool> gone{false};
  DmabufFrame f;
  f.fd = p.fd[1];
  f.hold = hold_until_read(f, flag(gone));
  f.hold.reset();
  CHECK_FALSE(gone);
  CHECK(
      eventually(acl::media::kReadWaitMs + 2000, [&] { return gone.load(); }));
}

TEST_CASE("a frame with nothing to hold holds nothing", "[read_hold]") {
  DmabufFrame f;
  CHECK(hold_until_read(f, nullptr) == nullptr);
  std::atomic<bool> gone{false};
  hold_until_read(f, flag(gone)).reset();  // no descriptor to ask
  CHECK(gone);
}
