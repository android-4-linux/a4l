// SPDX-License-Identifier: Apache-2.0
// Provenance: Mesa EGL/GLES public API (EGL_KHR_platform_wayland /
// EGL_KHR_platform_gbm, eglGetPlatformDisplayEXT from EGL_EXT_platform_base),
// wayland-egl (wl_egl_window_create/ resize/destroy), gbm public API
// (gbm_create_device, gbm_surface_*, gbm_bo_*), Khronos EGL/GLES2 headers,
// libdrm drm_fourcc.h. The wl_egl_window→EGLSurface and the
// gbm→EGLSurface→gbm_bo→dma-buf shapes are the standard Mesa idioms
// (Weston/kmscube, MIT). No GPL-3.0 sources.
//
// GlDevice/GlWindow are the abstract seam (gl_egl.h); this file holds the two
// self-contained backend implementations. A new backend is a new pair of
// classes here + a branch in GlDevice::Create — nothing else in the tree
// changes.

#include "gfx/gl_egl.h"

#if ACL_HAVE_GL

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <drm_fourcc.h>
#include <gbm.h>
#include <wayland-client.h>
#include <wayland-egl.h>

#include "log/log.h"

// EGL_EXT_present_opaque, which older EGL headers do not have.
#ifndef EGL_PRESENT_OPAQUE_EXT
#define EGL_PRESENT_OPAQUE_EXT 0x31DF
#endif

namespace acl::gfx {
namespace {
constexpr const char* kTag = "acl.gfx.gl";

// The gbm-backend buffer format. XRGB8888 (opaque) matches the presenter's
// default and the compositor's advertised XRGB8888 modifiers; a fullscreen GL
// app is opaque.
constexpr std::uint32_t kGbmFormat = GBM_FORMAT_XRGB8888;

// Whether a gbm window can be made in `format` and its frames presented. The
// two are the same layout; a frame goes out as XRGB8888 either way (a GL
// window is opaque), which is what the broker takes.
bool window_format(std::uint32_t format) {
  return format == GBM_FORMAT_XRGB8888 || format == GBM_FORMAT_ARGB8888;
}

// A config's native visual: on the gbm platform, the format a gbm surface
// has to have for the config to draw to it.
std::uint32_t visual_of(EGLDisplay dpy, EGLConfig config) {
  EGLint visual = 0;
  if (config == nullptr || eglGetConfigAttrib(dpy, config, EGL_NATIVE_VISUAL_ID,
                                              &visual) != EGL_TRUE) {
    return 0;
  }
  return static_cast<std::uint32_t>(visual);
}

// The displays of the gbm devices alive, for order_window_configs.
std::mutex g_gbm_displays_mutex;
std::vector<void*> g_gbm_displays;

std::string egl_err_str(EGLint e) {
  switch (e) {
    case EGL_SUCCESS:
      return "EGL_SUCCESS";
    case EGL_NOT_INITIALIZED:
      return "EGL_NOT_INITIALIZED";
    case EGL_BAD_ALLOC:
      return "EGL_BAD_ALLOC";
    case EGL_BAD_CONFIG:
      return "EGL_BAD_CONFIG";
    case EGL_BAD_MATCH:
      return "EGL_BAD_MATCH";
    case EGL_BAD_NATIVE_WINDOW:
      return "EGL_BAD_NATIVE_WINDOW";
    case EGL_BAD_DISPLAY:
      return "EGL_BAD_DISPLAY";
    case EGL_BAD_SURFACE:
      return "EGL_BAD_SURFACE";
    default: {
      char b[24];
      std::snprintf(b, sizeof b, "EGL_0x%x", e);
      return b;
    }
  }
}
std::string with_egl(const std::string& what) {
  return what + " (" + egl_err_str(eglGetError()) + ")";
}

// EGL_EXT_present_opaque: a window can be presented with its alpha ignored.
bool has_present_opaque(void* dpy) {
  constexpr std::string_view kName = "EGL_EXT_present_opaque";
  const char* list =
      eglQueryString(static_cast<EGLDisplay>(dpy), EGL_EXTENSIONS);
  std::string_view rest = list != nullptr ? list : "";
  while (!rest.empty()) {
    const std::size_t end = rest.find(' ');
    if (rest.substr(0, end) == kName)
      return true;
    if (end == std::string_view::npos)
      break;
    rest.remove_prefix(end + 1);
  }
  return false;
}

EGLDisplay platform_display(EGLenum platform, void* native, std::string* err) {
  auto getPlatformDisplay = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(
      eglGetProcAddress("eglGetPlatformDisplayEXT"));
  EGLDisplay dpy =
      getPlatformDisplay != nullptr
          ? getPlatformDisplay(platform, native, nullptr)
          : eglGetDisplay(reinterpret_cast<EGLNativeDisplayType>(native));
  if (dpy == EGL_NO_DISPLAY && err)
    *err = "eglGetPlatformDisplay returned EGL_NO_DISPLAY";
  return dpy;
}

// Choose a GLES window config + create a shared context on an
// already-initialized display. Shared by both backends. Returns "" on success
// (filling *ctx/*cfg/*renderer), else the error.
std::string bring_up_context(EGLDisplay dpy,
                             GlBackend backend,
                             EGLContext* ctx_out,
                             EGLConfig* cfg_out,
                             std::string* renderer_out,
                             int* max_window_out) {
  if (eglBindAPI(EGL_OPENGL_ES_API) != EGL_TRUE)
    return with_egl("eglBindAPI(ES) failed");

  // gbm requires ALPHA_SIZE 0 (opaque XRGB) and a native-visual match; wayland
  // allows an alpha channel (a subsurface may blend) and matches by attributes
  // only.
  const bool gbm = backend == GlBackend::Gbm;
  const EGLint cfg_attr[] = {EGL_SURFACE_TYPE,
                             EGL_WINDOW_BIT,
                             EGL_RENDERABLE_TYPE,
                             EGL_OPENGL_ES2_BIT,
                             EGL_RED_SIZE,
                             8,
                             EGL_GREEN_SIZE,
                             8,
                             EGL_BLUE_SIZE,
                             8,
                             EGL_ALPHA_SIZE,
                             gbm ? 0 : 8,
                             EGL_DEPTH_SIZE,
                             16,
                             EGL_STENCIL_SIZE,
                             8,
                             EGL_NONE};
  EGLConfig configs[64];
  EGLint n = 0;
  if (eglChooseConfig(dpy, cfg_attr, configs, 64, &n) != EGL_TRUE || n == 0)
    return with_egl("eglChooseConfig found no GLES2 window config");
  EGLConfig cfg = configs[0];
  if (gbm) {  // pick the config whose native visual id is our gbm/DRM fourcc
    for (EGLint i = 0; i < n; ++i) {
      EGLint vid = 0;
      if (eglGetConfigAttrib(dpy, configs[i], EGL_NATIVE_VISUAL_ID, &vid) ==
              EGL_TRUE &&
          static_cast<std::uint32_t>(vid) == kGbmFormat) {
        cfg = configs[i];
        break;
      }
    }
  }

  // Prefer a GLES3 context (libGDX GL30; backward-compatible with GLES2), fall
  // back to 2.
  EGLContext ctx = EGL_NO_CONTEXT;
  for (EGLint ver : {3, 2}) {
    const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, ver, EGL_NONE};
    ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
    if (ctx != EGL_NO_CONTEXT)
      break;
  }
  if (ctx == EGL_NO_CONTEXT)
    return with_egl("eglCreateContext failed");

  // GL_RENDERER needs a current context; EGL_KHR_surfaceless_context lets us do
  // it surfaceless.
  if (eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx) == EGL_TRUE) {
    const char* r = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    if (renderer_out)
      *renderer_out = (r != nullptr) ? r : "(unknown)";
    // V3D's is 4096, where its Vulkan driver has 7680.
    GLint buffer = 0;
    GLint view[2] = {0, 0};
    glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &buffer);
    glGetIntegerv(GL_MAX_VIEWPORT_DIMS, view);
    *max_window_out = std::max(std::min({buffer, view[0], view[1]}), 0);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  }
  *ctx_out = ctx;
  *cfg_out = cfg;
  return "";
}
}  // namespace

// ── GlWindow base ────────────────────────────────────────────────────────────
bool GlWindow::make_current(std::string* error) {
  if (eglMakeCurrent(static_cast<EGLDisplay>(dpy_),
                     static_cast<EGLSurface>(egl_),
                     static_cast<EGLSurface>(egl_),
                     static_cast<EGLContext>(ctx_)) != EGL_TRUE) {
    if (error)
      *error = with_egl("eglMakeCurrent(window) failed");
    return false;
  }
  return true;
}

bool GlWindow::read_rgba(std::vector<std::uint8_t>* out, std::string* error) {
  if (out == nullptr || width_ <= 0 || height_ <= 0) {
    if (error)
      *error = "read_rgba: no surface";
    return false;
  }
  const std::size_t row = static_cast<std::size_t>(width_) * 4;
  const std::size_t bytes = row * static_cast<std::size_t>(height_);
  std::vector<std::uint8_t> tmp(bytes);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, width_, height_, GL_RGBA, GL_UNSIGNED_BYTE, tmp.data());
  if (glGetError() != GL_NO_ERROR) {
    if (error)
      *error = "glReadPixels failed";
    return false;
  }
  // glReadPixels returns bottom-up rows; flip to top-down so a raster SkImage
  // is upright.
  out->resize(bytes);
  for (int y = 0; y < height_; ++y) {
    std::memcpy(out->data() + static_cast<std::size_t>(y) * row,
                tmp.data() + static_cast<std::size_t>(height_ - 1 - y) * row,
                row);
  }
  return true;
}

// ── Wayland backend
// ───────────────────────────────────────────────────────────
namespace {
class WaylandGlWindow final : public GlWindow {
 public:
  WaylandGlWindow(void* dpy, void* ctx, void* cfg)
      : GlWindow(GlBackend::Wayland, dpy, ctx, cfg) {}
  ~WaylandGlWindow() override {
    if (egl_ != nullptr)
      eglDestroySurface(static_cast<EGLDisplay>(dpy_),
                        static_cast<EGLSurface>(egl_));
    if (egl_win_ != nullptr)
      wl_egl_window_destroy(egl_win_);
    if (owned_surf_ != nullptr)
      wl_surface_destroy(owned_surf_);
  }

  // An offscreen window: drawn into on a surface of its own that is given no
  // role, so the compositor never shows it. Nothing swaps it; a swap would
  // wait for a frame callback that an unshown surface is never sent.
  void own_surface(struct wl_surface* s) { owned_surf_ = s; }

  bool init(void* wl_surface,
            int w,
            int h,
            void* egl_config,
            std::string* error) {
    if (wl_surface == nullptr) {
      if (error)
        *error = "make_window(wayland): null wl_surface";
      return false;
    }
    wl_surf_ = static_cast<struct wl_surface*>(wl_surface);
    egl_win_ = wl_egl_window_create(wl_surf_, w, h);
    if (egl_win_ == nullptr) {
      if (error)
        *error = "wl_egl_window_create failed";
      return false;
    }
    // The EGLSurface must share the app's context config (else eglMakeCurrent
    // EGL_BAD_MATCH).
    EGLConfig cfg = egl_config != nullptr ? static_cast<EGLConfig>(egl_config)
                                          : static_cast<EGLConfig>(cfg_);
    // An app's window is opaque whatever its config: Android shows nothing
    // behind it, and an app may leave any alpha in it. A compositor blends by
    // that alpha unless told not to.
    const EGLint opaque[] = {EGL_PRESENT_OPAQUE_EXT, EGL_TRUE, EGL_NONE};
    const bool app_window = egl_config != nullptr && owned_surf_ == nullptr;
    EGLSurface s = eglCreateWindowSurface(
        static_cast<EGLDisplay>(dpy_), cfg,
        reinterpret_cast<EGLNativeWindowType>(egl_win_),
        app_window && has_present_opaque(dpy_) ? opaque : nullptr);
    if (s == EGL_NO_SURFACE) {
      if (error)
        *error = with_egl("eglCreateWindowSurface(wl_egl_window) failed");
      return false;
    }
    egl_ = s;
    width_ = w;
    height_ = h;
    return true;
  }

  bool swap(DmabufFrame* /*out*/, std::string* error) override {
    // Mesa's Wayland WSI attaches/commits/throttles the wl_surface here — this
    // IS the present.
    if (eglSwapBuffers(static_cast<EGLDisplay>(dpy_),
                       static_cast<EGLSurface>(egl_)) != EGL_TRUE) {
      if (error)
        *error = with_egl("eglSwapBuffers failed");
      return false;
    }
    return true;
  }

  bool resize(int w, int h, std::string* /*error*/) override {
    if (w == width_ && h == height_)
      return true;
    wl_egl_window_resize(egl_win_, w, h, 0,
                         0);  // Mesa reallocates on the next swap
    width_ = w;
    height_ = h;
    return true;
  }

 private:
  struct wl_egl_window* egl_win_ = nullptr;
  struct wl_surface* wl_surf_ = nullptr;     // borrowed, unless owned below
  struct wl_surface* owned_surf_ = nullptr;  // an offscreen window's own
};

class WaylandGlDevice final : public GlDevice {
 public:
  WaylandGlDevice() : GlDevice(GlBackend::Wayland) {}
  ~WaylandGlDevice() override {
    if (compositor_ != nullptr)
      wl_compositor_destroy(compositor_);
    if (wrapper_ != nullptr)
      wl_proxy_wrapper_destroy(wrapper_);
    if (queue_ != nullptr)
      wl_event_queue_destroy(queue_);
    if (dpy_ != EGL_NO_DISPLAY && dpy_ != nullptr) {
      eglMakeCurrent(static_cast<EGLDisplay>(dpy_), EGL_NO_SURFACE,
                     EGL_NO_SURFACE, EGL_NO_CONTEXT);
      if (ctx_ != nullptr)
        eglDestroyContext(static_cast<EGLDisplay>(dpy_),
                          static_cast<EGLContext>(ctx_));
      eglTerminate(static_cast<EGLDisplay>(
          dpy_));  // wl_display is borrowed — not disconnected
    }
  }

  bool init(void* wl_display, std::string* error) {
    if (wl_display == nullptr) {
      if (error)
        *error = "CreateWayland: null wl_display";
      return false;
    }
    std::string e;
    EGLDisplay dpy = platform_display(EGL_PLATFORM_WAYLAND_KHR, wl_display, &e);
    if (dpy == EGL_NO_DISPLAY) {
      if (error)
        *error = "wayland: " + e;
      return false;
    }
    EGLint major = 0, minor = 0;
    if (eglInitialize(dpy, &major, &minor) != EGL_TRUE) {
      if (error)
        *error = with_egl("eglInitialize(wayland) failed");
      return false;
    }
    dpy_ = dpy;
    wl_display_ = static_cast<struct wl_display*>(wl_display);
    EGLContext ctx = EGL_NO_CONTEXT;
    EGLConfig cfg = nullptr;
    if (std::string ce = bring_up_context(dpy, GlBackend::Wayland, &ctx, &cfg,
                                          &renderer_, &max_window_);
        !ce.empty()) {
      if (error)
        *error = ce;
      return false;
    }
    ctx_ = ctx;
    cfg_ = cfg;
    log::i(kTag, "host GL device: {} (Wayland platform, EGL {}.{})", renderer_,
           major, minor);
    return true;
  }

  std::unique_ptr<GlWindow> make_window(
      int width,
      int height,
      void* native_surface,
      const std::vector<std::uint64_t>& /*modifiers*/,
      std::string* error,
      void* egl_config) override {
    auto win = std::make_unique<WaylandGlWindow>(dpy_, ctx_, cfg_);
    // No surface: an offscreen window, which is what a pbuffer becomes where
    // the platform has none. Mesa 25.0's Wayland platform has none (26.2's
    // has), and Chromium's GPU thread, which asks for one, crashed without it.
    struct wl_surface* own = nullptr;
    if (native_surface == nullptr) {
      own = offscreen_surface(error);
      if (own == nullptr)
        return nullptr;
      win->own_surface(own);
    }
    if (!win->init(own != nullptr ? own : native_surface, width, height,
                   egl_config, error))
      return nullptr;
    return win;
  }

 private:
  // A wl_surface with no role, from a wl_compositor bound on a queue of this
  // device's own: the display is a4l's, and its default queue is dispatched on
  // another thread. The compositor is bound once.
  struct wl_surface* offscreen_surface(std::string* error) {
    std::lock_guard<std::mutex> lk(mu_);
    if (compositor_ == nullptr && !bind_compositor()) {
      if (error)
        *error =
            "make_window(wayland): no wl_compositor for an offscreen "
            "surface";
      return nullptr;
    }
    struct wl_surface* s = wl_compositor_create_surface(compositor_);
    if (s == nullptr && error)
      *error = "make_window(wayland): wl_compositor_create_surface failed";
    else
      wl_display_flush(wl_display_);
    return s;
  }

  bool bind_compositor() {
    if (wl_display_ == nullptr)
      return false;
    if (queue_ == nullptr) {
      queue_ = wl_display_create_queue(wl_display_);
      wrapper_ = queue_ != nullptr ? static_cast<struct wl_display*>(
                                         wl_proxy_create_wrapper(wl_display_))
                                   : nullptr;
      if (wrapper_ == nullptr)
        return false;
      wl_proxy_set_queue(reinterpret_cast<struct wl_proxy*>(wrapper_), queue_);
    }
    struct wl_registry* reg = wl_display_get_registry(wrapper_);
    if (reg == nullptr)
      return false;
    static const struct wl_registry_listener kListener = {
        [](void* data, struct wl_registry* r, std::uint32_t name,
           const char* iface, std::uint32_t version) {
          auto* self = static_cast<WaylandGlDevice*>(data);
          if (self->compositor_ == nullptr &&
              std::strcmp(iface, wl_compositor_interface.name) == 0) {
            self->compositor_ = static_cast<struct wl_compositor*>(
                wl_registry_bind(r, name, &wl_compositor_interface,
                                 std::min<std::uint32_t>(version, 4)));
          }
        },
        [](void*, struct wl_registry*, std::uint32_t) {},
    };
    wl_registry_add_listener(reg, &kListener, this);
    const bool ok = wl_display_roundtrip_queue(wl_display_, queue_) >= 0;
    wl_registry_destroy(reg);
    return ok && compositor_ != nullptr;
  }

  struct wl_display* wl_display_ = nullptr;  // borrowed: a4l's connection
  std::mutex mu_;
  struct wl_event_queue* queue_ = nullptr;
  struct wl_display* wrapper_ = nullptr;  // wl_display_ on queue_
  struct wl_compositor* compositor_ = nullptr;
};
}  // namespace

// ── Gbm backend ──────────────────────────────────────────────────────────────
namespace {
class GbmGlWindow final : public GlWindow {
 public:
  GbmGlWindow(void* dpy, void* ctx, void* cfg, gbm_device* gbm)
      : GlWindow(GlBackend::Gbm, dpy, ctx, cfg), gbm_(gbm) {}
  ~GbmGlWindow() override {
    release_front();
    release_all_held();
    if (egl_ != nullptr)
      eglDestroySurface(static_cast<EGLDisplay>(dpy_),
                        static_cast<EGLSurface>(egl_));
    if (surf_ != nullptr)
      gbm_surface_destroy(surf_);
  }

  bool init(int w,
            int h,
            const std::vector<std::uint64_t>& modifiers,
            void* egl_config,
            std::string* error) {
    // The surface is made in the format of the app's config where a window can
    // have it. Mesa lets a config draw to a surface of another format with the
    // same channels; Qualcomm's driver does not ("gbm_surface bad match"), and
    // a surface the app's config cannot draw to leaves its context with
    // nothing to be made current on.
    const std::uint32_t wanted =
        visual_of(static_cast<EGLDisplay>(dpy_), egl_config);
    format_ = window_format(wanted) ? wanted : kGbmFormat;
    if (!make_gbm_surface(w, h, modifiers)) {
      if (error)
        *error = "gbm_surface_create failed";
      return false;
    }
    // Prefer the CALLER's config (the app's chosen EGLConfig) so a surface made
    // here is compatible with the app's context at eglMakeCurrent (else
    // EGL_BAD_MATCH silently kills the app's render loop). Fall back to the
    // device config if the app config can't back a gbm window surface.
    EGLSurface s = EGL_NO_SURFACE;
    if (egl_config != nullptr)
      s = eglCreateWindowSurface(
          static_cast<EGLDisplay>(dpy_), static_cast<EGLConfig>(egl_config),
          reinterpret_cast<EGLNativeWindowType>(surf_), nullptr);
    if (s != EGL_NO_SURFACE) {
      window_cfg_ = egl_config;
    } else {
      if (format_ != kGbmFormat) {  // the device's config is of kGbmFormat
        gbm_surface_destroy(surf_);
        surf_ = nullptr;
        format_ = kGbmFormat;
        if (!make_gbm_surface(w, h, modifiers)) {
          if (error)
            *error = "gbm_surface_create failed";
          return false;
        }
      }
      window_cfg_ = cfg_;
      s = eglCreateWindowSurface(
          static_cast<EGLDisplay>(dpy_), static_cast<EGLConfig>(cfg_),
          reinterpret_cast<EGLNativeWindowType>(surf_), nullptr);
    }
    if (s == EGL_NO_SURFACE) {
      if (error)
        *error = with_egl("eglCreateWindowSurface(gbm) failed");
      return false;
    }
    egl_ = s;
    width_ = w;
    height_ = h;
    return true;
  }

  bool swap(DmabufFrame* out, std::string* error) override {
    auto set = [&](const std::string& m) {
      if (error)
        *error = m;
      return false;
    };
    if (eglSwapBuffers(static_cast<EGLDisplay>(dpy_),
                       static_cast<EGLSurface>(egl_)) != EGL_TRUE)
      return set(with_egl("eglSwapBuffers failed"));

    if (!hold_)
      release_front();
    gbm_bo* bo = gbm_surface_lock_front_buffer(surf_);
    if (bo == nullptr)
      return set("gbm_surface_lock_front_buffer returned null");
    int index = -1;
    if (hold_) {
      // The driver hands back the same gbm_bo object each time a buffer
      // comes round, so the pointer is its identity.
      for (int i = 0; i < kMaxHeld; ++i) {
        if (held_[i].bo == bo)
          index = i;
      }
      for (int i = 0; index < 0 && i < kMaxHeld; ++i) {
        if (held_[i].bo == nullptr)
          index = i;
      }
      if (index < 0) {
        gbm_surface_release_buffer(surf_, bo);
        return set("more gbm buffers in rotation than can be tracked");
      }
      if (held_[index].locked) {
        // Locked twice without a release in between: the driver gave us a
        // buffer we still hold. Drop the new lock and keep the old.
        gbm_surface_release_buffer(surf_, bo);
        return set("the GL driver reused a buffer that is still held");
      }
      held_[index].bo = bo;
      held_[index].locked = true;
    } else {
      locked_ = bo;
    }
    const int fd =
        gbm_bo_get_fd(bo);  // a fresh dup we own; closed on release/destroy
    if (fd < 0) {
      if (hold_)
        release_buffer(index);
      return set("gbm_bo_get_fd failed");
    }
    if (hold_)
      held_[index].fd = fd;
    else
      exported_fd_ = fd;

    if (out != nullptr) {
      *out = DmabufFrame{};
      out->fd = fd;
      // The window's size, not the buffer's: NXP's gbm pads the height to whole
      // tiles and reports that, and the rows below the picture were shown.
      const std::uint32_t buffer_h = gbm_bo_get_height(bo);
      out->width =
          std::min(gbm_bo_get_width(bo), static_cast<std::uint32_t>(width_));
      out->height = std::min(buffer_h, static_cast<std::uint32_t>(height_));
      // Opaque whichever of the two formats the surface is in.
      out->drm_format = window_format(gbm_bo_get_format(bo))
                            ? kGbmFormat
                            : gbm_bo_get_format(bo);
      out->modifier = gbm_bo_get_modifier(bo);
      const int planes = gbm_bo_get_plane_count(bo);
      out->plane_count = planes > 0 ? static_cast<std::uint32_t>(planes) : 1u;
      if (out->plane_count > DmabufFrame::kMaxPlanes)
        out->plane_count = DmabufFrame::kMaxPlanes;
      std::uint64_t total = 0;
      for (std::uint32_t i = 0; i < out->plane_count; ++i) {
        out->planes[i].stride =
            gbm_bo_get_stride_for_plane(bo, static_cast<int>(i));
        out->planes[i].offset = gbm_bo_get_offset(bo, static_cast<int>(i));
        const std::uint64_t end =
            out->planes[i].offset +
            static_cast<std::uint64_t>(out->planes[i].stride) * buffer_h;
        if (end > total)
          total = end;
      }
      out->mem_size = total;
      out->modifier_tiled = out->modifier != DRM_FORMAT_MOD_LINEAR &&
                            out->modifier != DRM_FORMAT_MOD_INVALID;
      out->host_mapped = false;
      out->buffer_index = index;
    }
    return true;
  }

  bool has_free_buffer() const override {
    return surf_ == nullptr || gbm_surface_has_free_buffers(surf_) != 0;
  }
  bool has_alpha() const override { return format_ == GBM_FORMAT_ARGB8888; }
  bool set_hold_buffers(bool hold) override {
    if (hold == hold_)
      return true;
    release_front();
    release_all_held();
    hold_ = hold;
    return true;
  }
  void release_buffer(int index) override {
    if (index < 0 || index >= kMaxHeld || !held_[index].locked)
      return;
    if (held_[index].fd >= 0)
      ::close(held_[index].fd);
    held_[index].fd = -1;
    held_[index].locked = false;
    if (surf_ != nullptr)
      gbm_surface_release_buffer(surf_, held_[index].bo);
  }
  int held_buffers() const override {
    int n = 0;
    for (const Held& h : held_)
      n += h.locked ? 1 : 0;
    return n;
  }

  // CPU-map the presented (front) buffer -> top-down RGBA_8888. No GL context
  // needed, so it reads the real rendered content regardless of which
  // %fs/thread holds the context. Must follow swap().
  bool read_front_rgba(std::vector<std::uint8_t>* out,
                       std::string* error) override {
    if (out == nullptr || locked_ == nullptr || width_ <= 0 || height_ <= 0) {
      if (error)
        *error = "read_front_rgba: no front buffer";
      return false;
    }
    std::uint32_t stride = 0;
    void* map_data = nullptr;
    void* ptr = gbm_bo_map(locked_, 0, 0, static_cast<std::uint32_t>(width_),
                           static_cast<std::uint32_t>(height_),
                           GBM_BO_TRANSFER_READ, &stride, &map_data);
    if (ptr == nullptr) {
      if (error)
        *error = "gbm_bo_map failed";
      return false;
    }
    const std::size_t row = static_cast<std::size_t>(width_) * 4;
    out->resize(row * static_cast<std::size_t>(height_));
    for (int y = 0; y < height_; ++y) {
      const std::uint8_t* src = static_cast<const std::uint8_t*>(ptr) +
                                static_cast<std::size_t>(y) * stride;
      std::uint8_t* dst = out->data() + static_cast<std::size_t>(y) * row;
      for (int x = 0; x < width_;
           ++x) {  // XRGB8888 (mem B,G,R,X) -> RGBA (R,G,B,255)
        dst[x * 4 + 0] = src[x * 4 + 2];
        dst[x * 4 + 1] = src[x * 4 + 1];
        dst[x * 4 + 2] = src[x * 4 + 0];
        dst[x * 4 + 3] = 255;
      }
    }
    gbm_bo_unmap(locked_, map_data);
    return true;  // gbm is top-down; no flip
  }

  bool resize(int w, int h, std::string* error) override {
    if (w == width_ && h == height_)
      return true;
    release_front();
    release_all_held();
    if (egl_ != nullptr) {
      eglDestroySurface(static_cast<EGLDisplay>(dpy_),
                        static_cast<EGLSurface>(egl_));
      egl_ = nullptr;
    }
    if (surf_ != nullptr) {
      gbm_surface_destroy(surf_);
      surf_ = nullptr;
    }
    if (!make_gbm_surface(w, h, {})) {
      if (error)
        *error = "gbm_surface_create (resize) failed";
      return false;
    }
    // With the config the window was made with: the app's context is of it.
    EGLSurface s = eglCreateWindowSurface(
        static_cast<EGLDisplay>(dpy_),
        static_cast<EGLConfig>(window_cfg_ != nullptr ? window_cfg_ : cfg_),
        reinterpret_cast<EGLNativeWindowType>(surf_), nullptr);
    if (s == EGL_NO_SURFACE) {
      if (error)
        *error = with_egl("eglCreateWindowSurface(gbm resize) failed");
      return false;
    }
    egl_ = s;
    width_ = w;
    height_ = h;
    return true;
  }

 private:
  bool make_gbm_surface(int w,
                        int h,
                        const std::vector<std::uint64_t>& modifiers) {
    const std::uint32_t flags = GBM_BO_USE_RENDERING | GBM_BO_USE_SCANOUT;
    if (!modifiers.empty()) {
#if ACL_HAVE_GBM_SURFACE_MODIFIERS2
      surf_ = gbm_surface_create_with_modifiers2(
          gbm_, static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h),
          format_, modifiers.data(), modifiers.size(), flags);
#else  // gbm before Mesa 21.3: the same call, the usage left to the driver
      surf_ = gbm_surface_create_with_modifiers(
          gbm_, static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h),
          format_, modifiers.data(),
          static_cast<unsigned int>(modifiers.size()));
#endif
    }
    if (surf_ ==
        nullptr) {  // no modifiers given, or none supported by the driver
      surf_ = gbm_surface_create(gbm_, static_cast<std::uint32_t>(w),
                                 static_cast<std::uint32_t>(h), format_, flags);
    }
    return surf_ != nullptr;
  }
  void release_front() {
    if (exported_fd_ >= 0) {
      ::close(exported_fd_);
      exported_fd_ = -1;
    }
    if (locked_ != nullptr && surf_ != nullptr) {
      gbm_surface_release_buffer(surf_, locked_);
      locked_ = nullptr;
    }
  }

  // Give every held buffer back and forget them: the surface is going away
  // or changing, and its gbm_bo objects with it.
  void release_all_held() {
    for (int i = 0; i < kMaxHeld; ++i) {
      release_buffer(i);
      held_[i] = Held{};
    }
  }

  // Hold mode. Mesa's gbm surface rotates at most four color buffers.
  static constexpr int kMaxHeld = 4;
  struct Held {
    gbm_bo* bo = nullptr;  // identity; stays set after a release
    int fd = -1;           // the exported dma-buf, ours, open while locked
    bool locked = false;
  };
  Held held_[kMaxHeld];
  bool hold_ = false;

  gbm_device* gbm_ = nullptr;  // borrowed from the device
  gbm_surface* surf_ = nullptr;
  std::uint32_t format_ = kGbmFormat;  // the surface's
  void* window_cfg_ = nullptr;         // the EGLConfig the surface is of
  gbm_bo* locked_ = nullptr;  // front buffer currently held for the presenter
  int exported_fd_ =
      -1;  // dup'd fd handed out in the last DmabufFrame (we own it)
};

class GbmGlDevice final : public GlDevice {
 public:
  GbmGlDevice() : GlDevice(GlBackend::Gbm) {}
  ~GbmGlDevice() override {
    {
      const std::lock_guard<std::mutex> lock(g_gbm_displays_mutex);
      g_gbm_displays.erase(
          std::remove(g_gbm_displays.begin(), g_gbm_displays.end(), dpy_),
          g_gbm_displays.end());
    }
    if (dpy_ != EGL_NO_DISPLAY && dpy_ != nullptr) {
      eglMakeCurrent(static_cast<EGLDisplay>(dpy_), EGL_NO_SURFACE,
                     EGL_NO_SURFACE, EGL_NO_CONTEXT);
      if (ctx_ != nullptr)
        eglDestroyContext(static_cast<EGLDisplay>(dpy_),
                          static_cast<EGLContext>(ctx_));
      eglTerminate(static_cast<EGLDisplay>(dpy_));
    }
    if (gbm_ != nullptr)
      gbm_device_destroy(gbm_);
    if (drm_fd_ >= 0)
      ::close(drm_fd_);
  }

  bool init(std::string* error) {
    const char* node = std::getenv("ACL_GL_RENDER_NODE");
    if (node == nullptr || *node == '\0')
      node = "/dev/dri/renderD128";
    drm_fd_ = ::open(node, O_RDWR | O_CLOEXEC);
    if (drm_fd_ < 0) {
      if (error)
        *error =
            std::string("open ") + node + " failed: " + std::strerror(errno);
      return false;
    }
    gbm_ = gbm_create_device(drm_fd_);
    if (gbm_ == nullptr) {
      if (error)
        *error = "gbm_create_device failed on " + std::string(node);
      return false;
    }

    std::string e;
    EGLDisplay dpy = platform_display(EGL_PLATFORM_GBM_KHR, gbm_, &e);
    if (dpy == EGL_NO_DISPLAY) {
      if (error)
        *error = "gbm: " + e;
      return false;
    }
    EGLint major = 0, minor = 0;
    if (eglInitialize(dpy, &major, &minor) != EGL_TRUE) {
      if (error)
        *error = with_egl("eglInitialize(gbm) failed");
      return false;
    }
    dpy_ = dpy;
    EGLContext ctx = EGL_NO_CONTEXT;
    EGLConfig cfg = nullptr;
    if (std::string ce = bring_up_context(dpy, GlBackend::Gbm, &ctx, &cfg,
                                          &renderer_, &max_window_);
        !ce.empty()) {
      if (error)
        *error = ce;
      return false;
    }
    ctx_ = ctx;
    cfg_ = cfg;
    log::i(kTag, "host GL device: {} (gbm platform, EGL {}.{}, node {})",
           renderer_, major, minor, node);
    {
      const std::lock_guard<std::mutex> lock(g_gbm_displays_mutex);
      g_gbm_displays.push_back(dpy_);
    }
    return true;
  }

  std::unique_ptr<GlWindow> make_window(
      int width,
      int height,
      void* /*native_surface*/,
      const std::vector<std::uint64_t>& modifiers,
      std::string* error,
      void* egl_config) override {
    // Prefer the app's config so the surface is eglMakeCurrent-compatible with
    // the app's context (init falls back to the device's gbm-visual-matched
    // config if the app config can't back one).
    auto win = std::make_unique<GbmGlWindow>(dpy_, ctx_, cfg_, gbm_);
    if (!win->init(width, height, modifiers, egl_config, error))
      return nullptr;
    return win;
  }

 private:
  int drm_fd_ = -1;
  gbm_device* gbm_ = nullptr;
};
}  // namespace

// ── Factories (the single backend-selection point) ──────────────────────────
namespace {
// Whether `config`'s color buffer is one of the formats an Android window has.
// A config whose sizes cannot be read is kept.
bool android_color_format(EGLDisplay dpy, EGLConfig config) {
  EGLint r = 0, g = 0, b = 0, a = 0;
  if (eglGetConfigAttrib(dpy, config, EGL_RED_SIZE, &r) != EGL_TRUE ||
      eglGetConfigAttrib(dpy, config, EGL_GREEN_SIZE, &g) != EGL_TRUE ||
      eglGetConfigAttrib(dpy, config, EGL_BLUE_SIZE, &b) != EGL_TRUE ||
      eglGetConfigAttrib(dpy, config, EGL_ALPHA_SIZE, &a) != EGL_TRUE)
    return true;
  return (r == 5 && g == 6 && b == 5 && a == 0) ||
         (r == 8 && g == 8 && b == 8 && (a == 0 || a == 8)) ||
         (r == 10 && g == 10 && b == 10 && (a == 0 || a == 2)) ||
         (r == 16 && g == 16 && b == 16 && (a == 0 || a == 16));
}
}  // namespace

int order_window_configs(void* egl_display, void** configs, int count) {
  if (configs == nullptr || count < 1) {
    return count < 0 ? 0 : count;
  }
  const auto dpy = static_cast<EGLDisplay>(egl_display);
  void** const kept =
      std::stable_partition(configs, configs + count, [&](void* config) {
        return android_color_format(dpy, static_cast<EGLConfig>(config));
      });
  if (kept != configs)
    count = static_cast<int>(kept - configs);
  {
    const std::lock_guard<std::mutex> lock(g_gbm_displays_mutex);
    if (std::find(g_gbm_displays.begin(), g_gbm_displays.end(), egl_display) ==
        g_gbm_displays.end()) {
      return count;
    }
  }
  std::stable_partition(configs, configs + count, [&](void* config) {
    return window_format(visual_of(dpy, static_cast<EGLConfig>(config)));
  });
  return count;
}

std::unique_ptr<GlDevice> GlDevice::CreateWayland(void* wl_display,
                                                  std::string* error) {
  auto dev = std::make_unique<WaylandGlDevice>();
  if (!dev->init(wl_display, error))
    return nullptr;
  return dev;
}

std::unique_ptr<GlDevice> GlDevice::CreateGbm(std::string* error) {
  auto dev = std::make_unique<GbmGlDevice>();
  if (!dev->init(error))
    return nullptr;
  return dev;
}

std::unique_ptr<GlDevice> GlDevice::Create(void* wl_display,
                                           std::string* error) {
  // ACL_GL_BACKEND overrides the wl_display-based default (e.g. force gbm/KMS
  // under a compositor). Unknown values fall through to the default policy.
  const char* forced = std::getenv("ACL_GL_BACKEND");
  const bool want_gbm =
      (forced != nullptr && std::strcmp(forced, "gbm") == 0) ||
      (wl_display == nullptr &&
       !(forced != nullptr && std::strcmp(forced, "wayland") == 0));
  return want_gbm ? CreateGbm(error) : CreateWayland(wl_display, error);
}

}  // namespace acl::gfx

#endif  // ACL_HAVE_GL
