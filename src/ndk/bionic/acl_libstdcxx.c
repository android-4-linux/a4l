// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; the Itanium C++ ABI (one-time construction,
// section 3.3.3), the C++ standard's operator new and delete, and the symbols
// of the NDK's libstdc++.so. No GPL-3.0 sources.
//
// Staged as bionic libstdc++.so: the few C++ runtime calls an app library
// built with an old NDK takes from the system. The NDK's own libstdc++.so is
// for linking alone, every function in it returns at once, and an app library
// that ran with it crashed at its first `new`.
#include <android/log.h>
#include <limits.h>
#include <linux/futex.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <unistd.h>

#define EXPORT __attribute__((visibility("default")))
// An app library with operators of its own keeps them.
#define WEAK __attribute__((visibility("default"), weak))

EXPORT const char nothrow_object __asm__("_ZSt7nothrow") = 0;

static void* allocate(size_t size) {
  // Every object has an address of its own, also one of no size.
  void* p = malloc(size != 0 ? size : 1);
  if (p == NULL)
    __android_log_assert(NULL, "libstdc++", "new: no memory for %zu bytes",
                         size);
  return p;
}

WEAK void* _Znwm(size_t size) {
  return allocate(size);
}
WEAK void* _Znam(size_t size) {
  return allocate(size);
}
WEAK void* _ZnwmRKSt9nothrow_t(size_t size, const void* tag) {
  (void)tag;
  return malloc(size != 0 ? size : 1);
}
WEAK void* _ZnamRKSt9nothrow_t(size_t size, const void* tag) {
  (void)tag;
  return malloc(size != 0 ? size : 1);
}
WEAK void _ZdlPv(void* p) {
  free(p);
}
WEAK void _ZdaPv(void* p) {
  free(p);
}
WEAK void _ZdlPvRKSt9nothrow_t(void* p, const void* tag) {
  (void)tag;
  free(p);
}
WEAK void _ZdaPvRKSt9nothrow_t(void* p, const void* tag) {
  (void)tag;
  free(p);
}

// A guard is 64 bits, and its first byte is the ABI's: not 0 once the object
// is made. The states are kept in its first 32 bits, for the futex.
enum { NEW = 0, DONE = 1, BUSY = 0x100, AWAITED = 0x200 };

static void settle(atomic_int* guard, int state) {
  if (atomic_exchange_explicit(guard, state, memory_order_acq_rel) == AWAITED)
    syscall(__NR_futex, guard, FUTEX_WAKE_PRIVATE, INT_MAX, NULL, NULL, 0);
}

EXPORT int __cxa_guard_acquire(int64_t* object) {
  atomic_int* guard = (atomic_int*)object;
  int state = atomic_load_explicit(guard, memory_order_acquire);
  for (;;) {
    if (state == DONE)
      return 0;
    if (state == NEW) {
      if (atomic_compare_exchange_weak_explicit(
              guard, &state, BUSY, memory_order_acquire, memory_order_acquire))
        return 1;
      continue;
    }
    if (state == BUSY &&
        !atomic_compare_exchange_weak_explicit(
            guard, &state, AWAITED, memory_order_acquire, memory_order_acquire))
      continue;
    // Returns at once if it has changed since, and may return for no reason.
    syscall(__NR_futex, guard, FUTEX_WAIT_PRIVATE, AWAITED, NULL, NULL, 0);
    state = atomic_load_explicit(guard, memory_order_acquire);
  }
}

EXPORT void __cxa_guard_release(int64_t* object) {
  settle((atomic_int*)object, DONE);
}

EXPORT void __cxa_guard_abort(int64_t* object) {
  settle((atomic_int*)object, NEW);
}

EXPORT void __cxa_pure_virtual(void) {
  __android_log_assert(NULL, "libstdc++", "a pure virtual function was called");
}
