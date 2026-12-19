// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (issue #571); the Surface contract is that
// of android.view.Surface's Parcelable. No GPL-3.0 sources.
//
// A Surface another process draws into. Its owner, the process with the
// window, shows one plane: a SurfaceView's. Writing that view's Surface to a
// Parcel makes a socket pair, and one end goes with the Parcel. The process
// that reads it draws into an offscreen window of its own and sends each
// finished buffer over the socket, as a dma-buf; the owner puts it on the
// plane and says when the compositor is done with it.
//
// The messages are ipc::Message's. Owner to producer: SurfaceReady (first,
// with the DRM modifiers the plane takes), SurfaceResize, PresentState (the
// screen's refresh), FrameReleased. Producer to owner: PresentFrame, and
// nothing else. The owner trusts none of it: wm::check_frame.
#ifndef ACL_RUNTIME_REMOTE_SURFACE_H
#define ACL_RUNTIME_REMOTE_SURFACE_H

#include "acl_config.h"

#if ACL_HAVE_GL

#include <cstdint>
#include <functional>
#include <vector>

#include "gfx/dmabuf_frame.h"
#include "gfx/gl_egl.h"

namespace acl::runtime {

// ── The owner ──────────────────────────────────────────────────────────────

// Where the owner's frames go. Both are called with a lock held that
// plane_surface_end() takes, so neither runs once that has returned.
struct PlaneSink {
  std::function<void(const gfx::DmabufFrame&)> show;
  std::function<void()> hide;
};

// The plane backs a view of this size, whose Surface holds `handle`. Any
// Surface written before is another view's and ends.
void plane_surface_begin(std::int64_t handle,
                         int w,
                         int h,
                         std::uint32_t refresh_ns,
                         std::vector<std::uint64_t> modifiers,
                         PlaneSink sink);
// The view has another size. Cheap when it has not.
void plane_surface_resize(int w, int h);
// The view has no surface any more: every producer is told, and what one of
// them drew is taken off the plane. Does not wait for a producer. `handle` is
// what the view's Surface held; 0 for whatever is there.
void plane_surface_end(std::int64_t handle);
// The producer's end for the Surface that holds `handle`, for the caller to
// send and close. -1 if that is not the plane's, or too many are open.
int plane_surface_export(std::int64_t handle);

// ── The producer ───────────────────────────────────────────────────────────

// Takes the end a Parcel brought. The handle for Surface.mNativeObject, or 0.
std::int64_t remote_surface_adopt(int fd);
// Whether `window` is such a handle. Any thread, with any thread pointer.
bool remote_surface_is(const void* window);
// The owner's size for it. False if `window` is not one. As above.
bool remote_surface_size(const void* window, int* w, int* h);
// An EGLSurface of `config` on `dev` for it; null on failure.
void* remote_surface_create_egl(const void* window,
                                gfx::GlDevice* dev,
                                void* config);
// Whether `egl_surface` was made by it and not destroyed since.
bool remote_surface_is_egl(const void* egl_surface);
// Its eglSwapBuffers; false if it is not one. `run` runs the driver's swap
// where the context is bound (acl_gl_run_on_donor), or is null to do it here.
bool remote_surface_swap(void* egl_surface,
                         void (*run)(void (*fn)(void*), void* arg));
// The app is destroying it.
void remote_surface_egl_destroyed(void* egl_surface);

}  // namespace acl::runtime

#endif  // ACL_HAVE_GL
#endif  // ACL_RUNTIME_REMOTE_SURFACE_H
