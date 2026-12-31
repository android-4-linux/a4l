// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; NDK docs (ANativeWindow_lock,
// ANativeWindow_unlockAndPost, ANativeWindow_setBuffersGeometry,
// ANativeWindow_Buffer). No GPL-3.0 sources.
//
// A SurfaceView's window that an app draws into with the CPU: a video player
// with a decoder of its own (Prime Video). The app says how large its picture
// is and in which format, locks the window, writes the pixels and posts them.
// Each posted picture is copied to a dma-buf and shown on the plane the view
// is backed by (remote_surface.h), scaled to the view there.
//
// The app's pixels are kept in memory of a4l's own between two locks, so what
// was drawn before is still there, as ANativeWindow_lock promises.

#ifndef ACL_RUNTIME_CPU_WINDOW_H
#define ACL_RUNTIME_CPU_WINDOW_H

#include <cstdint>

#include "ndk/bionic_runtime.h"

namespace acl::runtime {

// `handle` is what the view's Surface holds in mNativeObject. Each returns 0
// or a negative errno: -ENODEV when no view is backed by the plane with that
// handle, or any more. Any thread.

// The picture's size and WINDOW_FORMAT_* from the next lock on. 0 x 0 is the
// view's own size, and format 0 the one it has. Any format is taken, as an
// engine that draws with GL gives its own; the lock fails with one that is not
// RGBA_8888, RGBX_8888 or RGB_565.
int cpu_window_geometry(std::int64_t handle, int w, int h, int format);
int cpu_window_lock(std::int64_t handle, ndk::AnwBuffer* out);
int cpu_window_post(std::int64_t handle);

}  // namespace acl::runtime

#endif  // ACL_RUNTIME_CPU_WINDOW_H
