// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l implementation. No GPL-3.0 sources.
//
// The windows that are open, newest last, for threads that do not own them.

#ifndef ACL_WM_LIVE_STACK_H
#define ACL_WM_LIVE_STACK_H

#include <algorithm>
#include <mutex>
#include <shared_mutex>
#include <utility>
#include <vector>

namespace acl::wm {

// Holds no ownership. An object's owner adds it once it is ready and removes
// it before destroying it; remove() waits for the threads that are using one,
// so none is left with a pointer to what is gone.
template <typename T>
class LiveStack {
 public:
  // The newest object, which stays valid while this is held. Hold it for the
  // call only, and never on a thread that adds or removes meanwhile.
  class Ref {
   public:
    Ref(std::shared_lock<std::shared_mutex> lk, T* p)
        : lk_(std::move(lk)), p_(p) {}
    explicit operator bool() const noexcept { return p_ != nullptr; }
    T* operator->() const noexcept { return p_; }
    T* get() const noexcept { return p_; }

   private:
    std::shared_lock<std::shared_mutex> lk_;
    T* p_;
  };

  Ref newest() {
    std::shared_lock<std::shared_mutex> lk(mu_);
    T* p = live_.empty() ? nullptr : live_.back();
    return {std::move(lk), p};
  }
  void add(T* p) {
    if (p == nullptr)
      return;
    std::lock_guard<std::shared_mutex> lk(mu_);
    live_.push_back(p);
  }
  void remove(const T* p) {
    std::lock_guard<std::shared_mutex> lk(mu_);
    live_.erase(std::remove(live_.begin(), live_.end(), p), live_.end());
  }

 private:
  std::shared_mutex mu_;
  std::vector<T*> live_;
};

}  // namespace acl::wm

#endif  // ACL_WM_LIVE_STACK_H
