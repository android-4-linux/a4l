// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; libwayland-client event queues
// (wl_display_prepare_read_queue(3)), xdg-shell xdg_wm_base.ping. No GPL-3.0
// sources.
//
// Answers the compositor's xdg_wm_base.ping while the app keeps the thread that
// reads the connection busy, as one does that starts up: its window is there by
// then and the compositor asks whether it is alive. KWin waits 2 s, takes no
// later answer, and draws the window gray until it asks again.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>

struct wl_display;
struct wl_event_queue;
struct wl_proxy;

namespace acl::wm {

class PingThread {
 public:
  PingThread() = default;
  ~PingThread() { stop(); }
  PingThread(const PingThread&) = delete;
  PingThread& operator=(const PingThread&) = delete;

  // Moves `wm_base`'s events to a queue of their own and starts the thread.
  // Where it reads the connection, `wake` has the owner's thread look at what
  // came for it: the descriptor does not turn readable for that again. Objects
  // made from `wm_base` after this would be on that queue too.
  bool start(wl_display* display,
             wl_proxy* wm_base,
             std::function<void()> wake);
  // Before `wm_base` and the display are gone.
  void stop() noexcept;

  // The owner's thread, each time it has read the connection: answers the pings
  // it read.
  void read() noexcept;
  // Whether the thread has read the connection since this was last asked.
  bool took_read() noexcept {
    return took_.exchange(false, std::memory_order_acq_rel);
  }

 private:
  void run() noexcept;
  bool wait(int fd, int timeout_ms) const noexcept;

  wl_display* display_ = nullptr;
  wl_proxy* wm_base_ = nullptr;
  wl_event_queue* queue_ = nullptr;
  std::function<void()> wake_;
  std::thread thread_;
  std::atomic<std::uint64_t> reads_{0};  // by the owner's thread
  std::atomic<bool> took_{false};
  int stop_fd_ = -1;
};

}  // namespace acl::wm
