// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design; poll(2); the kernel's dma-buf
// documentation (driver-api/dma-buf). No GPL-3.0 sources.
#include "media/read_hold.h"

#include <poll.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#include "log/log.h"

namespace acl::media {
namespace {

constexpr const char* kTag = "acl.media.hold";

struct Waiting {
  std::array<int, gfx::DmabufFrame::kMaxPlanes> fds{};
  std::size_t count = 0;
  std::shared_ptr<void> keep;
};

// Whether every read and write of the buffers is done, waiting up to `ms`.
// A descriptor that cannot be asked counts as done.
bool idle(const Waiting& w, int ms) {
  const auto until =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  for (std::size_t i = 0; i < w.count; ++i) {
    for (;;) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                            until - std::chrono::steady_clock::now())
                            .count();
      pollfd p{w.fds[i], POLLOUT, 0};
      const int r = ::poll(&p, 1, left > 0 ? static_cast<int>(left) : 0);
      if (r < 0 && errno == EINTR)
        continue;
      if (r == 0)
        return false;
      break;
    }
  }
  return true;
}

// ACL_MC_DIAG: how many buffers came back, and how many were still read then.
void tally(bool was_read) {
  static const bool diag = std::getenv("ACL_MC_DIAG") != nullptr;
  if (!diag)
    return;
  static std::atomic<std::uint64_t> back{0}, read{0};
  const std::uint64_t n = ++back;
  const std::uint64_t m = was_read ? ++read : read.load();
  if (n % 60 == 0)
    log::i(kTag, "{} buffers came back, {} of them still being read", n, m);
}

// The thread that waits. Made at the first buffer that is still read, and
// never ended: a decoder's last frames may outlive the codec.
class Waiter {
 public:
  static Waiter& get() {
    static auto* const w = new Waiter();
    return *w;
  }
  void add(Waiting w) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!started_) {
      try {
        std::thread([this] { run(); }).detach();
      } catch (const std::system_error&) {
        return;  // no thread to be had: given back as it is
      }
      started_ = true;
    }
    waiting_.push_back(std::move(w));
    cv_.notify_one();
  }

 private:
  void run() {
    std::unique_lock<std::mutex> lk(mu_);
    for (;;) {
      cv_.wait(lk, [this] { return !waiting_.empty(); });
      // In the order they came: the reads end in about that order.
      Waiting w = std::move(waiting_.front());
      waiting_.pop_front();
      lk.unlock();
      if (!idle(w, kReadWaitMs)) {
        static std::atomic<bool> said{false};
        if (!said.exchange(true))
          log::w(kTag,
                 "a frame was still being read after {} ms; its buffer goes "
                 "back to the decoder",
                 kReadWaitMs);
      }
      w = {};  // outside the lock: this may run the decoder's code
      lk.lock();
    }
  }
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Waiting> waiting_;
  bool started_ = false;
};

}  // namespace

std::shared_ptr<void> hold_until_read(const gfx::DmabufFrame& frame,
                                      std::shared_ptr<void> keep) {
  if (keep == nullptr)
    return keep;
  Waiting w;
  const auto add = [&w](int fd) {
    for (std::size_t i = 0; i < w.count; ++i)
      if (w.fds[i] == fd)
        return;
    if (fd >= 0 && w.count < w.fds.size())
      w.fds[w.count++] = fd;
  };
  add(frame.fd);
  for (const gfx::DmabufFrame::Plane& p : frame.planes)
    add(p.fd);
  void* const at = keep.get();
  w.keep = std::move(keep);
  return {at, [w = std::move(w)](void*) mutable {
            const bool done = idle(w, 0);
            tally(!done);
            if (!done)
              Waiter::get().add(std::move(w));
            w.keep.reset();
          }};
}

}  // namespace acl::media
