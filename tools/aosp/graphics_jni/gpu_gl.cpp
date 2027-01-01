// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l implementation. Khronos EGL and OpenGL ES
// specifications (EGL_KHR_platform_gbm, EGL_EXT_image_dma_buf_import,
// EGL_EXT_image_dma_buf_import_modifiers, GL_OES_EGL_image), gbm public API
// (gbm.h), Skia public Ganesh GL API. No GPL-3.0 sources.
#include "gpu_gl.h"

#define EGL_NO_X11
#define MESA_EGL_NO_X11_HEADERS
#include <EGL/egl.h>
#include <EGL/eglext.h>

#include <dlfcn.h>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <list>
#include <mutex>
#include <utility>

#include "GrBackendSurface.h"
#include "SkCanvas.h"
#include "SkPaint.h"
#include "gpu/gl/GrGLAssembleInterface.h"
#include "gpu/gl/GrGLInterface.h"

// gbm's public types, declared here: the Android tree has no host gbm.
struct gbm_device;
struct gbm_bo;
union gbm_bo_handle;

namespace acl_gl {
namespace {

constexpr uint32_t kGbmUseRendering = 1u << 2;  // GBM_BO_USE_RENDERING
constexpr uint32_t kGbmUseLinear = 1u << 4;     // GBM_BO_USE_LINEAR
constexpr EGLenum kPlatformGbm = 0x31D7;        // EGL_PLATFORM_GBM_KHR
constexpr unsigned kGlTexture2d = 0x0DE1;       // GL_TEXTURE_2D
constexpr unsigned kGlRgba8 = 0x8058;           // GL_RGBA8
constexpr unsigned kGlVendor = 0x1F00, kGlRenderer = 0x1F01,
                   kGlVersion = 0x1F02, kGlNoError = 0;
constexpr int kSlots = 4;  // gpu_dmabuf.cpp's kBuffers

// Everything is opened at run time: the library stays loadable on a machine
// with none of it.
struct Api {
  gbm_device* (*create_device)(int) = nullptr;
  void (*device_destroy)(gbm_device*) = nullptr;
  gbm_bo* (*bo_create)(gbm_device*, uint32_t, uint32_t, uint32_t, uint32_t) =
      nullptr;
  gbm_bo* (*bo_create_with_modifiers)(gbm_device*,
                                      uint32_t,
                                      uint32_t,
                                      uint32_t,
                                      const uint64_t*,
                                      unsigned) = nullptr;
  int (*modifier_planes)(gbm_device*, uint32_t, uint64_t) = nullptr;
  void (*bo_destroy)(gbm_bo*) = nullptr;
  int (*bo_get_fd)(gbm_bo*) = nullptr;
  uint64_t (*bo_get_modifier)(gbm_bo*) = nullptr;
  int (*bo_get_plane_count)(gbm_bo*) = nullptr;
  uint32_t (*bo_get_stride)(gbm_bo*) = nullptr;
  uint32_t (*bo_get_offset)(gbm_bo*, int) = nullptr;

  decltype(&::eglGetProcAddress) get_proc = nullptr;
  decltype(&::eglInitialize) initialize = nullptr;
  decltype(&::eglTerminate) terminate = nullptr;
  decltype(&::eglBindAPI) bind_api = nullptr;
  decltype(&::eglQueryString) query_string = nullptr;
  decltype(&::eglCreateContext) create_context = nullptr;
  decltype(&::eglDestroyContext) destroy_context = nullptr;
  decltype(&::eglMakeCurrent) make_current = nullptr;
  decltype(&::eglGetCurrentContext) current_context = nullptr;
  PFNEGLGETPLATFORMDISPLAYEXTPROC get_platform_display = nullptr;
  PFNEGLCREATEIMAGEKHRPROC create_image = nullptr;
  PFNEGLDESTROYIMAGEKHRPROC destroy_image = nullptr;
  PFNEGLQUERYDMABUFMODIFIERSEXTPROC query_modifiers = nullptr;

  void* gles = nullptr;
  const unsigned char* (*get_string)(unsigned) = nullptr;
  unsigned (*get_error)() = nullptr;
  void (*gen_textures)(int, unsigned*) = nullptr;
  void (*delete_textures)(int, const unsigned*) = nullptr;
  void (*bind_texture)(unsigned, unsigned) = nullptr;
  void (*image_target_texture)(unsigned, void*) = nullptr;
} api;

struct Slot {
  gbm_bo* bo = nullptr;
  int fd = -1;
  EGLImageKHR image = EGL_NO_IMAGE_KHR;
  unsigned texture = 0;
  sk_sp<SkSurface> surface;
  AclDmabuf info{};
};

gbm_device* g_gbm = nullptr;
EGLDisplay g_dpy = EGL_NO_DISPLAY;
EGLContext g_ctx = EGL_NO_CONTEXT;
bool g_modifiers = false;  // EGL_EXT_image_dma_buf_import_modifiers
Slot g_slots[kSlots];

template <typename T>
bool sym(void* lib, T& fn, const char* name) {
  fn = reinterpret_cast<T>(::dlsym(lib, name));
  return fn != nullptr;
}

// A GL or EGL entry point: from EGL, or from libGLESv2, where an EGL older than
// 1.5 leaves the core functions.
void* gl_proc(const char* name) {
  if (void* p = reinterpret_cast<void*>(api.get_proc(name)))
    return p;
  return ::dlsym(api.gles, name);
}
template <typename T>
bool proc(T& fn, const char* name) {
  fn = reinterpret_cast<T>(gl_proc(name));
  return fn != nullptr;
}

bool load() {
  void* gbm = ::dlopen("libgbm.so.1", RTLD_NOW | RTLD_LOCAL);
  void* egl = ::dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
  api.gles = ::dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_LOCAL);
  if (gbm == nullptr || egl == nullptr || api.gles == nullptr) {
    std::fprintf(stderr, "acl-gpu: gles: no libgbm, libEGL or libGLESv2\n");
    return false;
  }
  // These two are optional: without them a buffer is LINEAR.
  sym(gbm, api.bo_create_with_modifiers, "gbm_bo_create_with_modifiers");
  sym(gbm, api.modifier_planes, "gbm_device_get_format_modifier_plane_count");
  const bool ok =
      sym(gbm, api.create_device, "gbm_create_device") &&
      sym(gbm, api.device_destroy, "gbm_device_destroy") &&
      sym(gbm, api.bo_create, "gbm_bo_create") &&
      sym(gbm, api.bo_destroy, "gbm_bo_destroy") &&
      sym(gbm, api.bo_get_fd, "gbm_bo_get_fd") &&
      sym(gbm, api.bo_get_modifier, "gbm_bo_get_modifier") &&
      sym(gbm, api.bo_get_plane_count, "gbm_bo_get_plane_count") &&
      sym(gbm, api.bo_get_stride, "gbm_bo_get_stride") &&
      sym(gbm, api.bo_get_offset, "gbm_bo_get_offset") &&
      sym(egl, api.get_proc, "eglGetProcAddress") &&
      sym(egl, api.initialize, "eglInitialize") &&
      sym(egl, api.terminate, "eglTerminate") &&
      sym(egl, api.bind_api, "eglBindAPI") &&
      sym(egl, api.query_string, "eglQueryString") &&
      sym(egl, api.create_context, "eglCreateContext") &&
      sym(egl, api.destroy_context, "eglDestroyContext") &&
      sym(egl, api.make_current, "eglMakeCurrent") &&
      sym(egl, api.current_context, "eglGetCurrentContext") &&
      proc(api.get_platform_display, "eglGetPlatformDisplayEXT") &&
      proc(api.create_image, "eglCreateImageKHR") &&
      proc(api.destroy_image, "eglDestroyImageKHR") &&
      proc(api.get_string, "glGetString") &&
      proc(api.get_error, "glGetError") &&
      proc(api.gen_textures, "glGenTextures") &&
      proc(api.delete_textures, "glDeleteTextures") &&
      proc(api.bind_texture, "glBindTexture") &&
      proc(api.image_target_texture, "glEGLImageTargetTexture2DOES");
  if (!ok)
    std::fprintf(stderr, "acl-gpu: gles: an entry point is missing\n");
  return ok;
}

// Whether the space-separated `list` has the whole word `name`.
bool has(const char* list, const char* name) {
  const std::size_t n = std::strlen(name);
  for (const char* p = list; p != nullptr && (p = std::strstr(p, name));
       p += n) {
    if ((p == list || p[-1] == ' ') && (p[n] == ' ' || p[n] == '\0'))
      return true;
  }
  return false;
}

bool open_node(const char* node) {
  const int fd = ::open(node, O_RDWR | O_CLOEXEC);
  if (fd < 0)
    return false;
  // The device keeps the descriptor for as long as it lives.
  gbm_device* gbm = api.create_device(fd);
  EGLDisplay dpy = EGL_NO_DISPLAY;
  EGLContext ctx = EGL_NO_CONTEXT;
  bool up = false;
  if (gbm != nullptr) {
    dpy = api.get_platform_display(kPlatformGbm, gbm, nullptr);
    up = dpy != EGL_NO_DISPLAY && api.initialize(dpy, nullptr, nullptr);
  }
  if (up && api.bind_api(EGL_OPENGL_ES_API)) {
    const char* ext = api.query_string(dpy, EGL_EXTENSIONS);
    if (has(ext, "EGL_KHR_no_config_context") &&
        has(ext, "EGL_KHR_surfaceless_context") &&
        has(ext, "EGL_EXT_image_dma_buf_import")) {
      g_modifiers = has(ext, "EGL_EXT_image_dma_buf_import_modifiers") &&
                    proc(api.query_modifiers, "eglQueryDmaBufModifiersEXT");
      for (const EGLint version : {3, 2}) {
        const EGLint attribs[] = {EGL_CONTEXT_CLIENT_VERSION, version,
                                  EGL_NONE};
        ctx =
            api.create_context(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attribs);
        if (ctx != EGL_NO_CONTEXT)
          break;
      }
    }
  }
  if (ctx != EGL_NO_CONTEXT &&
      api.make_current(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
    g_gbm = gbm;
    g_dpy = dpy;
    g_ctx = ctx;
    return true;
  }
  if (ctx != EGL_NO_CONTEXT)
    api.destroy_context(dpy, ctx);
  if (up)
    api.terminate(dpy);
  if (gbm != nullptr)
    api.device_destroy(gbm);
  ::close(fd);
  return false;
}

const char* gl_string(unsigned name) {
  const auto* s = reinterpret_cast<const char*>(api.get_string(name));
  return s != nullptr ? s : "?";
}

// The compositor's modifiers the GPU can render to, of one plane: the
// compressed layouts of some GPUs keep their metadata in a second.
std::vector<uint64_t> usable_modifiers(const std::vector<uint64_t>& allowed) {
  std::vector<uint64_t> out;
  EGLint n = 0;
  if (!g_modifiers || api.bo_create_with_modifiers == nullptr ||
      api.modifier_planes == nullptr ||
      !api.query_modifiers(g_dpy, DRM_FORMAT_ARGB8888, 0, nullptr, nullptr,
                           &n) ||
      n <= 0)
    return out;
  std::vector<EGLuint64KHR> mods(static_cast<std::size_t>(n));
  std::vector<EGLBoolean> external(static_cast<std::size_t>(n));
  if (!api.query_modifiers(g_dpy, DRM_FORMAT_ARGB8888, n, mods.data(),
                           external.data(), &n))
    return out;
  for (std::size_t i = 0; i < mods.size() && i < static_cast<std::size_t>(n);
       ++i) {
    if (!external[i] &&
        api.modifier_planes(g_gbm, DRM_FORMAT_ARGB8888, mods[i]) == 1 &&
        (allowed.empty() ||
         std::find(allowed.begin(), allowed.end(), mods[i]) != allowed.end()))
      out.push_back(mods[i]);
  }
  return out;
}

void drop(Slot& s) {
  s.surface.reset();
  if (s.texture != 0)
    api.delete_textures(1, &s.texture);
  if (s.image != EGL_NO_IMAGE_KHR)
    api.destroy_image(g_dpy, s.image);
  if (s.fd >= 0)
    ::close(s.fd);
  if (s.bo != nullptr)
    api.bo_destroy(s.bo);
  s = Slot{};
}

// Fills `s` from its buffer object: the descriptor, and a texture Skia draws
// into. The texture is taken as RGBA; the driver stores the buffer's order.
bool wrap(Slot& s, int w, int h, GrDirectContext* gr) {
  s.fd = api.bo_get_fd(s.bo);
  if (s.fd < 0)
    return false;
  const uint64_t modifier = api.bo_get_modifier(s.bo);
  s.info.fd = s.fd;
  s.info.width = static_cast<uint32_t>(w);
  s.info.height = static_cast<uint32_t>(h);
  s.info.plane_count = 1;
  s.info.offsets[0] = api.bo_get_offset(s.bo, 0);
  s.info.strides[0] = api.bo_get_stride(s.bo);
  // A buffer made without modifiers was asked for LINEAR.
  s.info.modifier =
      modifier == DRM_FORMAT_MOD_INVALID ? DRM_FORMAT_MOD_LINEAR : modifier;
  s.info.drm_format = DRM_FORMAT_ARGB8888;
  EGLint attribs[] = {EGL_WIDTH,
                      w,
                      EGL_HEIGHT,
                      h,
                      EGL_LINUX_DRM_FOURCC_EXT,
                      static_cast<EGLint>(DRM_FORMAT_ARGB8888),
                      EGL_DMA_BUF_PLANE0_FD_EXT,
                      s.fd,
                      EGL_DMA_BUF_PLANE0_OFFSET_EXT,
                      static_cast<EGLint>(s.info.offsets[0]),
                      EGL_DMA_BUF_PLANE0_PITCH_EXT,
                      static_cast<EGLint>(s.info.strides[0]),
                      EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT,
                      static_cast<EGLint>(s.info.modifier & 0xffffffffu),
                      EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT,
                      static_cast<EGLint>(s.info.modifier >> 32),
                      EGL_NONE};
  if (!g_modifiers)
    attribs[12] = EGL_NONE;  // the two modifier attributes are not known
  s.image = api.create_image(g_dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT,
                             nullptr, attribs);
  if (s.image == EGL_NO_IMAGE_KHR)
    return false;
  for (int i = 0; i < 8 && api.get_error() != kGlNoError; ++i) {
  }
  api.gen_textures(1, &s.texture);
  api.bind_texture(kGlTexture2d, s.texture);
  api.image_target_texture(kGlTexture2d, s.image);
  api.bind_texture(kGlTexture2d, 0);
  const bool bound = api.get_error() == kGlNoError;
  gr->resetContext(kTextureBinding_GrGLBackendState);
  if (!bound)
    return false;
  GrGLTextureInfo ti;
  ti.fTarget = kGlTexture2d;
  ti.fID = s.texture;
  ti.fFormat = kGlRgba8;
  s.surface = SkSurface::MakeFromBackendTexture(
      gr, GrBackendTexture(w, h, GrMipmapped::kNo, ti),
      kTopLeft_GrSurfaceOrigin, 1, kRGBA_8888_SkColorType, nullptr, nullptr);
  return s.surface != nullptr;
}

// A frame's buffer as a texture. The inode names the buffer: its descriptor
// is another one each time.
struct Import {
  dev_t dev = 0;
  ino_t ino = 0;
  uint32_t width = 0, height = 0, stride = 0, offset = 0, format = 0;
  uint64_t modifier = 0;
  EGLImageKHR image = EGL_NO_IMAGE_KHR;
  unsigned texture = 0;
  int in_use = 0;  // Skia images made of it
  std::chrono::steady_clock::time_point last;
};

// As many as gpu_dmabuf.cpp keeps of Vulkan imports, and for as long.
constexpr std::size_t kMaxImports = 48;
constexpr std::chrono::seconds kImportIdle{1};
std::mutex g_imports_mu;  // Skia may let go of an image on any thread
std::list<Import> g_imports;

void destroy_import(const Import& i) {
  if (i.texture != 0)
    api.delete_textures(1, &i.texture);
  if (i.image != EGL_NO_IMAGE_KHR)
    api.destroy_image(g_dpy, i.image);
}

// Lets go of the imports nothing uses that were idle, and of the oldest
// unused ones while there are too many. Under g_imports_mu.
void prune_imports(std::chrono::steady_clock::time_point now) {
  for (auto it = g_imports.begin(); it != g_imports.end();) {
    if (it->in_use == 0 && now - it->last >= kImportIdle) {
      destroy_import(*it);
      it = g_imports.erase(it);
    } else {
      ++it;
    }
  }
  while (g_imports.size() > kMaxImports) {
    auto oldest = g_imports.end();
    for (auto it = g_imports.begin(); it != g_imports.end(); ++it) {
      if (it->in_use == 0 &&
          (oldest == g_imports.end() || it->last < oldest->last))
        oldest = it;
    }
    if (oldest == g_imports.end())
      break;  // every one is in use
    destroy_import(*oldest);
    g_imports.erase(oldest);
  }
}

// Points `i`'s texture at its image, for the frame now in the buffer.
bool attach(const Import& i) {
  for (int n = 0; n < 8 && api.get_error() != kGlNoError; ++n) {
  }
  api.bind_texture(kGlTexture2d, i.texture);
  api.image_target_texture(kGlTexture2d, i.image);
  api.bind_texture(kGlTexture2d, 0);
  return api.get_error() == kGlNoError;
}

}  // namespace

sk_sp<SkImage> import_frame(GrDirectContext* gr,
                            int fd,
                            uint32_t width,
                            uint32_t height,
                            uint32_t stride,
                            uint32_t offset,
                            uint32_t drm_format,
                            uint64_t modifier,
                            std::shared_ptr<void> keep,
                            bool alpha) {
  struct stat st{};
  if (gr == nullptr || ::fstat(fd, &st) != 0)
    return nullptr;
  // Without the modifier attributes the driver would guess the layout.
  if (!g_modifiers && modifier != DRM_FORMAT_MOD_LINEAR)
    return nullptr;
  const auto now = std::chrono::steady_clock::now();
  std::unique_lock<std::mutex> lk(g_imports_mu);
  prune_imports(now);
  auto it =
      std::find_if(g_imports.begin(), g_imports.end(), [&](const Import& i) {
        return i.ino == st.st_ino && i.dev == st.st_dev && i.width == width &&
               i.height == height && i.stride == stride && i.offset == offset &&
               i.format == drm_format && i.modifier == modifier;
      });
  if (it == g_imports.end()) {
    Import i;
    i.dev = st.st_dev;
    i.ino = st.st_ino;
    i.width = width;
    i.height = height;
    i.stride = stride;
    i.offset = offset;
    i.format = drm_format;
    i.modifier = modifier;
    EGLint attribs[] = {EGL_WIDTH,
                        static_cast<EGLint>(width),
                        EGL_HEIGHT,
                        static_cast<EGLint>(height),
                        EGL_LINUX_DRM_FOURCC_EXT,
                        static_cast<EGLint>(drm_format),
                        EGL_DMA_BUF_PLANE0_FD_EXT,
                        fd,
                        EGL_DMA_BUF_PLANE0_OFFSET_EXT,
                        static_cast<EGLint>(offset),
                        EGL_DMA_BUF_PLANE0_PITCH_EXT,
                        static_cast<EGLint>(stride),
                        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT,
                        static_cast<EGLint>(modifier & 0xffffffffu),
                        EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT,
                        static_cast<EGLint>(modifier >> 32),
                        EGL_NONE};
    if (!g_modifiers)
      attribs[12] = EGL_NONE;
    i.image = api.create_image(g_dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT,
                               nullptr, attribs);
    if (i.image == EGL_NO_IMAGE_KHR)
      return nullptr;
    api.gen_textures(1, &i.texture);
    g_imports.push_back(i);
    it = std::prev(g_imports.end());
  }
  it->last = now;
  const bool attached = attach(*it);
  gr->resetContext(kTextureBinding_GrGLBackendState);
  if (!attached) {
    // The driver samples such a buffer through an external texture only.
    if (it->in_use == 0) {
      destroy_import(*it);
      g_imports.erase(it);
    }
    return nullptr;
  }
  ++it->in_use;
  struct Held {
    Import* import;  // stays while it is in use: the list does not move it
    std::shared_ptr<void> keep;
  };
  auto* held = new Held{&*it, std::move(keep)};
  GrGLTextureInfo ti;
  ti.fTarget = kGlTexture2d;
  ti.fID = it->texture;
  ti.fFormat = kGlRgba8;
  const GrBackendTexture bt(static_cast<int>(width), static_cast<int>(height),
                            GrMipmapped::kNo, ti);
  // A null image has called the release proc, which takes the lock.
  lk.unlock();
  return SkImage::MakeFromTexture(
      gr, bt, kTopLeft_GrSurfaceOrigin,
      alpha ? kRGBA_8888_SkColorType : kRGB_888x_SkColorType,
      alpha ? kPremul_SkAlphaType : kOpaque_SkAlphaType, nullptr,
      [](SkImage::ReleaseContext p) {
        auto* h = static_cast<Held*>(p);
        {
          std::lock_guard<std::mutex> release(g_imports_mu);
          --h->import->in_use;
          h->import->last = std::chrono::steady_clock::now();
        }
        delete h;
      },
      held);
}

bool open_device() {
  if (g_ctx != EGL_NO_CONTEXT)
    return true;
  if (!load())
    return false;
  const char* asked = std::getenv("ACL_DRM_RENDER_NODE");
  bool ok = false;
  if (asked != nullptr && *asked != '\0') {
    ok = open_node(asked);
  } else {
    for (int i = 128; i < 136 && !ok; ++i) {
      char node[32];
      std::snprintf(node, sizeof node, "/dev/dri/renderD%d", i);
      ok = open_node(node);
    }
  }
  if (!ok) {
    std::fprintf(stderr, "acl-gpu: gles: no render node has OpenGL ES\n");
    return false;
  }
  std::fprintf(stderr, "acl-gpu: drawing with OpenGL ES: %s, %s\n",
               gl_string(kGlRenderer), gl_string(kGlVersion));
  return true;
}

std::string driver_id() {
  std::uint64_t h = 1469598103934665603ull;  // FNV-1a
  for (const unsigned name : {kGlVendor, kGlRenderer, kGlVersion}) {
    for (const char* p = gl_string(name);; ++p) {
      h = (h ^ static_cast<std::uint8_t>(*p)) * 1099511628211ull;
      if (*p == '\0')
        break;
    }
  }
  char id[32];
  std::snprintf(id, sizeof id, "/gles-%016llx",
                static_cast<unsigned long long>(h));
  return id;
}

sk_sp<GrDirectContext> make_context(const GrContextOptions& options) {
  sk_sp<const GrGLInterface> gl = GrGLMakeAssembledGLESInterface(
      nullptr, [](void*, const char* name) -> GrGLFuncPtr {
        return reinterpret_cast<GrGLFuncPtr>(gl_proc(name));
      });
  sk_sp<GrDirectContext> gr =
      gl ? GrDirectContext::MakeGL(std::move(gl), options) : nullptr;
  if (!gr)
    std::fprintf(stderr, "acl-gpu: gles: MakeGL fail\n");
  return gr;
}

bool make_current() {
  return api.current_context() == g_ctx ||
         api.make_current(g_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, g_ctx);
}

bool target(int index,
            int w,
            int h,
            const std::vector<uint64_t>& allowed,
            GrDirectContext* gr,
            AclDmabuf* out) {
  Slot& s = g_slots[index];
  if (s.surface) {
    *out = s.info;
    return true;
  }
  const auto uw = static_cast<uint32_t>(w), uh = static_cast<uint32_t>(h);
  const std::vector<uint64_t> mods = usable_modifiers(allowed);
  if (!mods.empty()) {
    s.bo = api.bo_create_with_modifiers(g_gbm, uw, uh, DRM_FORMAT_ARGB8888,
                                        mods.data(),
                                        static_cast<unsigned>(mods.size()));
    if (s.bo != nullptr && api.bo_get_plane_count(s.bo) == 1 &&
        wrap(s, w, h, gr)) {
      *out = s.info;
      return true;
    }
    drop(s);
  }
  s.bo = api.bo_create(g_gbm, uw, uh, DRM_FORMAT_ARGB8888,
                       kGbmUseRendering | kGbmUseLinear);
  if (s.bo != nullptr && wrap(s, w, h, gr)) {
    *out = s.info;
    return true;
  }
  drop(s);
  std::fprintf(stderr, "acl-gpu: gles: no %dx%d frame buffer\n", w, h);
  return false;
}

SkSurface* slot_surface(int index) {
  return g_slots[index].surface.get();
}

bool copy_into(int index, SkSurface* frame, GrDirectContext* gr) {
  SkSurface* to = g_slots[index].surface.get();
  if (to == nullptr)
    return false;
  SkPaint paint;
  paint.setBlendMode(SkBlendMode::kSrc);  // the frame's alpha is kept
  frame->draw(to->getCanvas(), 0, 0, SkSamplingOptions(), &paint);
  to->flush();
  return gr->submit(/*syncCpu=*/true);
}

void drop_targets(GrDirectContext* gr) {
  for (Slot& s : g_slots)
    drop(s);
  gr->resetContext(kTextureBinding_GrGLBackendState);
}

}  // namespace acl_gl
