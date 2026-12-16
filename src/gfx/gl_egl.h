// SPDX-License-Identifier: Apache-2.0
// Provenance: Mesa EGL/GLES public API (EGL_KHR_platform_wayland,
// EGL_KHR_platform_gbm, EGL_EXT_platform_base's eglGetPlatformDisplayEXT),
// wayland-egl (wl_egl_window_*), gbm public API (gbm.h), Khronos EGL/GLES2
// headers, libdrm drm_fourcc.h. ADR-4 (zero-copy present, hwui dropped),
// plan.md §2/A02 (SurfaceView → wl_subsurface). No GPL-3.0 sources.
//
// The host GL device (GLSurfaceView path): a headless GPU OpenGL ES context,
// the native underside of an app's GLThread —
// com.google.android.gles_jni.EGLImpl and android.opengl.GLES20 run on THIS
// context (host Mesa), and EGLImpl's eglCreateWindowSurface targets a window
// owned here.
//
// GlDevice / GlWindow are ABSTRACT — the pluggable seam. Each backend is a
// self-contained implementation (in gl_egl.cpp) selected once by
// GlDevice::Create; every layer above (the EGLImpl/GLES20 JNI, the present
// path) uses the seam and never branches on backend, and a new backend is a new
// class that touches none of the others:
//
//   Wayland (default, compositor path): eglGetPlatformDisplay(WAYLAND, a4l's
//   wl_display);
//     a window is a wl_egl_window on the SurfaceView's wl_(sub)surface, and
//     swap() lets Mesa's Wayland WSI allocate buffers (linux-dmabuf +
//     modifiers) and present/composite it — SurfaceView → wl_subsurface falls
//     out for free.
//   Gbm (no-compositor / automotive KMS): eglGetPlatformDisplay(GBM, a DRM
//   render node);
//     swap() exports the front gbm_bo as a dma-buf for a4l's own presenter,
//     uniform with the Vulkan path.
//
// Compiled only when the host offers EGL + GLESv2 + gbm + wayland-egl
// (ACL_HAVE_GL).

#ifndef ACL_GFX_GL_EGL_H
#define ACL_GFX_GL_EGL_H

#include "acl_config.h"

#if ACL_HAVE_GL

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "gfx/dmabuf_frame.h"  // gfx::DmabufFrame (the gbm-path present interchange)

namespace acl::gfx {

enum class GlBackend { Wayland, Gbm };

// A backend's GLES render window: the seam the JNI/present layers drive.
// Concrete subclasses (in gl_egl.cpp) own the backend-specific surface
// (wl_egl_window / gbm_surface); the common EGL handles + make_current live on
// the base. Owned by the caller; must not outlive its GlDevice.
class GlWindow {
 public:
  virtual ~GlWindow() = default;
  GlWindow(const GlWindow&) = delete;
  GlWindow& operator=(const GlWindow&) = delete;

  int width() const { return width_; }
  int height() const { return height_; }
  GlBackend backend() const { return backend_; }
  bool exports_dmabuf() const { return backend_ == GlBackend::Gbm; }
  void* egl_surface() const {
    return egl_;
  }  // EGLSurface — EGLImpl's window-surface result

  // The EGLSurface has been destroyed by the one it was handed to: an app's
  // engine calls eglDestroySurface on what eglCreateWindowSurface gave it.
  // From here this window has no EGLSurface and destroys none. The handle is
  // the driver's again, and the next surface made may be given the same one.
  void surrender_egl_surface() { egl_ = nullptr; }

  // Make this window's EGLSurface + context current on the calling thread
  // (common to all backends).
  bool make_current(std::string* error);

  // Present the just-rendered GLES frame. Wayland: Mesa commits the
  // (sub)surface (this IS the present) and *out is left empty. Gbm: the swapped
  // front gbm_bo is locked and *out filled with its dma-buf (fd owned by this
  // window, valid until the next swap/destruction) for a4l's presenter. `out`
  // may be null when the caller doesn't need the export.
  virtual bool swap(DmabufFrame* out, std::string* error) = 0;

  // Hold mode, for a consumer in another process (ADR-0009 C3). By default a
  // gbm window keeps one front buffer: swap() gives back the previous one, on
  // the understanding that the presenter is done with it. A consumer across a
  // socket is done when it says so, not when the next frame is drawn. With
  // hold mode on, swap() releases nothing: every exported buffer stays locked
  // (the GL driver will not render into it) until release_buffer() names it.
  // Each frame's DmabufFrame::buffer_index says which buffer it is. Gbm only;
  // false elsewhere.
  virtual bool set_hold_buffers(bool /*hold*/) { return false; }
  // Whether the surface's buffers have an alpha channel. swap() gives every
  // frame's format as the opaque one all the same: an app that draws to a
  // window leaves what it likes in the alpha. The caller that knows the alpha
  // is meant names the format with alpha itself.
  virtual bool has_alpha() const { return false; }
  // Give buffer `index` back to the GL driver. No-op if it is not held.
  virtual void release_buffer(int /*index*/) {}
  // How many buffers are held right now.
  virtual int held_buffers() const { return 0; }
  // Whether the driver has a buffer to draw the next frame into. False when
  // every buffer of the surface is held: a frame drawn then is lost, since
  // its swap has nothing to put in front. Always true where nothing is held.
  virtual bool has_free_buffer() const { return true; }

  // Resize (SurfaceHolder.surfaceChanged). Wayland resizes the wl_egl_window;
  // gbm recreates the gbm_surface. Cheap no-op when unchanged.
  virtual bool resize(int width, int height, std::string* error) = 0;

  // Read the just-rendered frame back as tightly-packed, top-down RGBA_8888
  // (the software producer path for a TextureView's SurfaceTexture). Must be
  // called with THIS window's context current and after the app's draw but
  // before the next swap (reads the GL back buffer). `out` is resized to
  // width*height*4. Backend-independent (plain glReadPixels + a vertical flip).
  bool read_rgba(std::vector<std::uint8_t>* out, std::string* error);

  // Read the PRESENTED (front) buffer back as top-down RGBA_8888 by CPU-mapping
  // it — no GL context needed, so it works regardless of which thread/%fs holds
  // the context (unlike glReadPixels). Must be called AFTER swap() (which locks
  // the front buffer). Gbm only; base returns false.
  virtual bool read_front_rgba(std::vector<std::uint8_t>* /*out*/,
                               std::string* error) {
    if (error)
      *error = "read_front_rgba: unsupported backend";
    return false;
  }

 protected:
  GlWindow(GlBackend backend,
           void* egl_display,
           void* egl_context,
           void* egl_config)
      : backend_(backend),
        dpy_(egl_display),
        ctx_(egl_context),
        cfg_(egl_config) {}
  GlBackend backend_;
  void* dpy_ = nullptr;  // EGLDisplay  (opaque in the header)
  void* ctx_ = nullptr;  // EGLContext
  void* cfg_ = nullptr;  // EGLConfig
  void* egl_ = nullptr;  // EGLSurface  (set by the subclass at creation)
  int width_ = 0;
  int height_ = 0;
};

// The process-wide host GL device: an EGL display + shared GLES context on one
// platform. ABSTRACT — GlDevice::Create picks the concrete backend. Create*
// return nullptr with *error when the host lacks the pieces (callers SKIP, they
// don't fail). The device outlives the windows it makes; both share its
// context.
class GlDevice {
 public:
  virtual ~GlDevice() = default;
  GlDevice(const GlDevice&) = delete;
  GlDevice& operator=(const GlDevice&) = delete;

  // The single backend-selection entry — the ONLY place the backend is chosen,
  // so every layer above stays backend-agnostic through the GlWindow seam. A
  // non-null `wl_display` selects the Wayland platform (compositor path); null
  // selects gbm (no-compositor/KMS). ACL_GL_BACKEND=wayland|gbm forces one (gbm
  // even under a compositor — to exercise KMS).
  static std::unique_ptr<GlDevice> Create(void* wl_display, std::string* error);

  // The concrete backends, if a caller wants one explicitly (Create fronts
  // these).
  static std::unique_ptr<GlDevice> CreateWayland(void* wl_display,
                                                 std::string* error);
  static std::unique_ptr<GlDevice> CreateGbm(std::string* error);

  GlBackend backend() const { return backend_; }
  const std::string& renderer() const {
    return renderer_;
  }  // GL_RENDERER string

  // How many pixels wide or high a window GL draws to may be; 0: not known.
  int max_window() const { return max_window_; }

  // EGL handles the JNI EGLImpl layer binds onto — its EGL10 display/context
  // are these, so an app GLThread's eglMakeCurrent lands on this device.
  void* egl_display() const { return dpy_; }
  void* egl_context() const { return ctx_; }
  void* egl_config() const { return cfg_; }

  // Create a WxH GLES render window sharing this device's context.
  //   Wayland: `native_surface` is a struct wl_surface* to render into (the
  //   SurfaceView's
  //     subsurface, or the toplevel for a fullscreen GL app); `modifiers`
  //     unused.
  //   Gbm: `native_surface` ignored; `modifiers` is the compositor's advertised
  //   DRM set so
  //     the gbm_bo is allocated scanout-tiled.
  // `egl_config` (an EGLConfig, opaque here) is the config the EGLSurface is
  // created with; pass the app's chosen config so its context and this window
  // surface match on eglMakeCurrent. nullptr -> the device's own config (the
  // standalone probe path).
  virtual std::unique_ptr<GlWindow> make_window(
      int width,
      int height,
      void* native_surface,
      const std::vector<std::uint64_t>& modifiers,
      std::string* error,
      void* egl_config = nullptr) = 0;

 protected:
  explicit GlDevice(GlBackend backend) : backend_(backend) {}
  GlBackend backend_;
  std::string renderer_;
  int max_window_ = 0;
  void* dpy_ = nullptr;  // EGLDisplay  (set by the subclass' bring-up)
  void* ctx_ = nullptr;  // EGLContext
  void* cfg_ = nullptr;  // EGLConfig
};

// Puts first, in the order they came, the configs a gbm device's window can
// be made for: those whose native visual is a format the window's frames are
// presented in. An app takes the first config that has the sizes it asked for,
// and with a driver that ties a config to one surface format (Qualcomm's) the
// first is as likely one a4l cannot make a window for. Leaves `configs` as it
// is for a display that is not a gbm device's. `configs` are EGLConfigs.
//
// Before that it drops the configs whose color format no Android window has
// (RGBA4444, RGBA5551 and the like, which Vivante's EGL lists): Android's are
// RGB565, RGBX8888, RGBA8888, RGBA1010102 and RGBA16F. An engine that scores
// the configs itself (SDL, asking for 3-3-2 bits) otherwise takes the
// smallest, and a compositor need not show a buffer of that format: NXP's
// Weston shows nothing for RGBA4444. Where that would drop every config they
// are all kept. Returns how many configs are left, at the front of `configs`.
int order_window_configs(void* egl_display, void** configs, int count);

}  // namespace acl::gfx

#endif  // ACL_HAVE_GL
#endif  // ACL_GFX_GL_EGL_H
