// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code. No GPL-3.0 sources.
//
// The app's window, for the code that has the desktop show a dialog: whether it
// is on screen, and the name a dialog gives to be attached to it.
#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <utility>

namespace acl::wm {

class ShownWindow {
 public:
  // This run is to open a window.
  void expect() {
    const std::lock_guard<std::mutex> lock(mu_);
    expected_ = true;
  }
  // Its first frame is on the way to the screen.
  void shown() {
    {
      const std::lock_guard<std::mutex> lock(mu_);
      if (shown_)
        return;
      shown_ = true;
    }
    cv_.notify_all();
  }
  // The compositor's handle for it (xdg-foreign); empty when it is gone.
  void set_handle(std::string handle) {
    const std::lock_guard<std::mutex> lock(mu_);
    handle_ = std::move(handle);
  }
  // Waits until the window is up. Without a window to come it does not.
  void await(std::chrono::milliseconds limit) {
    std::unique_lock<std::mutex> lock(mu_);
    if (expected_)
      cv_.wait_for(lock, limit, [this] { return shown_; });
  }
  // As the desktop portals' parent_window. Empty: not known.
  std::string parent() {
    const std::lock_guard<std::mutex> lock(mu_);
    return handle_.empty() ? std::string{} : "wayland:" + handle_;
  }

 private:
  std::mutex mu_;
  std::condition_variable cv_;
  bool expected_ = false;
  bool shown_ = false;
  std::string handle_;
};

inline ShownWindow& shown_window() {
  static ShownWindow w;
  return w;
}

}  // namespace acl::wm
