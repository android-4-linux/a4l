// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test (video to a window that closes). No GPL-3.0
// sources.
//
// The open windows a decoder's thread sends its frames to (wm::LiveStack).

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <thread>

#include "wm/live_stack.h"

using acl::wm::LiveStack;

TEST_CASE("live stack: the newest open window is the one used", "[wm]") {
  LiveStack<int> s;
  int a = 1, b = 2;
  CHECK_FALSE(s.newest());
  s.add(&a);
  s.add(&b);
  CHECK(s.newest().get() == &b);
  s.remove(&b);  // the window on top closes: the one under it is used again
  CHECK(s.newest().get() == &a);
  s.remove(&a);
  CHECK_FALSE(s.newest());
}

TEST_CASE("live stack: a window under the newest closes", "[wm]") {
  LiveStack<int> s;
  int a = 1, b = 2;
  s.add(&a);
  s.add(&b);
  s.remove(&a);
  CHECK(s.newest().get() == &b);
  s.remove(&a);  // not there: nothing happens
  s.add(nullptr);
  CHECK(s.newest().get() == &b);
}

TEST_CASE("live stack: closing waits for a thread that uses it", "[wm]") {
  LiveStack<int> s;
  int a = 1;
  s.add(&a);
  std::atomic<bool> using_it{false}, done{false};
  std::thread t([&] {
    const auto ref = s.newest();
    using_it = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    done = true;
  });
  while (!using_it)
    std::this_thread::yield();
  s.remove(&a);
  CHECK(done);
  t.join();
}
