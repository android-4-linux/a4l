// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; libwayland-client event queues
// (wl_display_prepare_read_queue(3)), eventfd(2), poll(2). No GPL-3.0 sources.
#include "wm/ping_thread.h"

#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <wayland-client.h>

#include <chrono>
#include <system_error>
#include <utility>

#include "log/log.h"

namespace acl::wm {
namespace {
constexpr const char* kTag = "acl.wm.ping";
// How long the connection stays unread before this thread reads it. Where the
// owner's thread does, as it does within a frame, this one only wakes up.
constexpr int kUnreadMs = 200;
// An app that has not read for this long is not answered for: Android's own
// limit for input ("isn't responding"). The compositor may then offer to end
// it.
constexpr auto kHung = std::chrono::seconds(5);
}  // namespace

bool PingThread::start(wl_display* display,
                       wl_proxy* wm_base,
                       std::function<void()> wake) {
  if (display == nullptr || wm_base == nullptr || thread_.joinable())
    return false;
  stop_fd_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  queue_ = stop_fd_ < 0 ? nullptr : wl_display_create_queue(display);
  if (queue_ == nullptr) {
    stop();
    return false;
  }
  display_ = display;
  wm_base_ = wm_base;
  wake_ = std::move(wake);
  wl_proxy_set_queue(wm_base, queue_);
  try {
    thread_ = std::thread([this] { run(); });
  } catch (const std::system_error& e) {
    log::w(kTag, "no thread to answer pings: {}", e.what());
    stop();
    return false;
  }
  return true;
}

void PingThread::stop() noexcept {
  if (thread_.joinable()) {
    const std::uint64_t one = 1;
    [[maybe_unused]] const auto n = ::write(stop_fd_, &one, sizeof one);
    thread_.join();
  }
  if (queue_ != nullptr) {
    if (wm_base_ != nullptr)
      wl_proxy_set_queue(wm_base_, nullptr);
    wl_event_queue_destroy(queue_);
    queue_ = nullptr;
  }
  if (stop_fd_ >= 0)
    ::close(stop_fd_);
  stop_fd_ = -1;
  wm_base_ = nullptr;
}

void PingThread::read() noexcept {
  reads_.fetch_add(1, std::memory_order_acq_rel);
  if (queue_ != nullptr)
    wl_display_dispatch_queue_pending(display_, queue_);
}

// Waits for `fd` (-1: for the time only); false once stopped, or with `fd`
// failed.
bool PingThread::wait(int fd, int timeout_ms) const noexcept {
  pollfd p[2] = {{stop_fd_, POLLIN, 0}, {fd, POLLIN, 0}};
  ::poll(p, 2, timeout_ms);
  return p[0].revents == 0 && (p[1].revents & (POLLERR | POLLHUP)) == 0;
}

void PingThread::run() noexcept {
  const int fd = wl_display_get_fd(display_);
  std::uint64_t seen = reads_.load(std::memory_order_acquire);
  auto last_read = std::chrono::steady_clock::now();
  while (wait(fd, -1)) {
    if (!wait(-1, kUnreadMs))
      return;
    const auto now = std::chrono::steady_clock::now();
    if (const std::uint64_t n = reads_.load(std::memory_order_acquire);
        n != seen) {
      seen = n;
      last_read = now;
      continue;
    }
    // Idle until now: the owner had nothing to read before this.
    if (!took_.load(std::memory_order_acquire))
      last_read = now;
    if (now - last_read > kHung)
      continue;
    if (wl_display_prepare_read_queue(display_, queue_) == 0) {
      pollfd p{fd, POLLIN, 0};
      if (::poll(&p, 1, 0) > 0) {
        took_.store(true, std::memory_order_release);
        if (wl_display_read_events(display_) < 0)
          return;
      } else {
        wl_display_cancel_read(display_);
      }
    }
    if (wl_display_dispatch_queue_pending(display_, queue_) < 0)
      return;
    wl_display_flush(display_);  // all of it, or the owner's next one sends it
    wake_();
  }
}

}  // namespace acl::wm
