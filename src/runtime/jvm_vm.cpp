// SPDX-License-Identifier: Apache-2.0
// Provenance: specs/runtime.md (pending), JNI Invocation API & JNI Functions
// docs (Oracle/OpenJDK), ADR-0001. No GPL-3.0 sources.
//
// OpenJDK-backed VM (ADR-0001 fallback). Embeds HotSpot via the JNI Invocation
// API. This runs stock JVM bytecode (.class/.jar); DEX bytecode is not loaded
// by a stock JVM — a d8-reversal/dex2jar step feeds this path later. HotSpot
// permits exactly one VM per process and does not support re-creation after
// DestroyJavaVM, so tests spawn a dedicated process.

#include "runtime/jvm_vm.h"
#include "input/keysym_text.h"

#include <sys/eventfd.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include <poll.h>
#include <variant>
#include <vector>

#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <functional>
#include <numbers>
#include <system_error>

#include <dlfcn.h>
#include <jni.h>
#include <jvmti.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include "acl_config.h"
#include "runtime/jni_stamp.h"
// These register with or without sdbus-c++: the D-Bus half of each is gated
// inside the module, and a class whose natives were left unbound throws
// UnsatisfiedLinkError at the app.
#include "svc/appearance/appearance.h"
#include "svc/battery/battery_jni.h"
#include "svc/bluetooth/bt_jni.h"
#include "svc/keystore/keystore_jni.h"
#include "svc/modem/modem_jni.h"
#include "svc/mpris/mpris_jni.h"
#include "svc/net/connectivity_jni.h"
#include "svc/notify/notify_jni.h"
#include "svc/nsd/nsd_jni.h"
#include "svc/power/power_jni.h"
#include "svc/share/share_jni.h"
#include "svc/storage/storage_jni.h"

#include "svc/camera/camera_jni.h"
#include "svc/location/location_jni.h"
#include "svc/permission/permission_jni.h"
#include "svc/permission/permission_store.h"
#include "svc/sensor/sensor_jni.h"
#if ACL_HAVE_PIPEWIRE || ACL_HAVE_ALSA
#include "audio/audio_jni.h"
#endif
#include "audio/audio.h"
#include "audio/audio_record.h"
#include "gfx/gfx.h"
#if ACL_HAVE_VULKAN
#include "gfx/gfx_vk.h"  // S3b: VkRenderTarget import_pixels_to_dmabuf
#endif
#if ACL_HAVE_GL
#include "gfx/ahardware_buffer.h"  // Flutter external textures: AHardwareBuffer EGLImage translation
#include "gfx/egl10_jni.h"  // GLSurfaceView: com.google.android.gles_jni.EGLImpl natives
#include "gfx/egl14_jni.h"  // android.opengl.EGL14 natives (ExoPlayer PlaceholderSurface / video)
#include "gfx/egl_blit.h"  // ACL_PRESENT_EGL: an EGL window the frame is drawn to
#include "gfx/gl_egl.h"  // GLSurfaceView: host GL device (EGLImpl get_display)
#include "gfx/surface_texture_gl.h"  // SurfaceTexture frames in the app's GL
#include "runtime/remote_surface.h"
#endif
#include "log/log.h"
#include "log/shutdown.h"
#include "ndk/bionic/acl_system_props.h"  // the properties, shared with libandroid
#include "ndk/bionic_runtime.h"
#include "ndk/native_bind.h"
#include "ndk/webview_functor_vk.h"  // WebView AwDrawFn Vulkan functor %fs-bridge wrappers
#include "pkg/apk.h"  // AAssetManager provider: read+inflate app assets from the APK
#include "runtime/audio_effect_jni.h"
#include "runtime/audio_record_jni.h"
#include "runtime/audio_track_jni.h"  // the framework AudioTrack over audio::Track
#include "runtime/binder_link_jni.h"
#include "runtime/camcorder_profile_jni.h"
#include "runtime/debug_heap_jni.h"
#include "runtime/framework_natives.h"
#include "runtime/image_reader_jni.h"  // media_jni loadLibrary -> ImageReader natives (M3c)
#include "runtime/media_codec_jni.h"
#include "runtime/media_player_jni.h"
#include "runtime/media_recorder_jni.h"
#include "runtime/native_activity_jni.h"
#include "runtime/ndk_audio.h"
#include "runtime/plane_dump.h"
#include "runtime/plane_stats.h"
#include "runtime/process_proc_jni.h"
#include "runtime/renderscript_jni.h"  // rs_jni loadLibrary -> a4l's RenderScript  // media_jni loadLibrary -> MediaCodec natives (M5)
#include "runtime/test_fling.h"
#include "runtime/time_zone.h"
#include "runtime/tone_generator_jni.h"
#include "runtime/vsync_cap.h"
#include "svc/svc.h"
#include "wm/back_gesture.h"
#include "wm/input_gate.h"
#include "wm/present.h"
#include "wm/shown_window.h"
#include "wm/split_present.h"
#include "wm/toplevel_bounds.h"
#include "wm/touch_pointer.h"
#include "wm/touch_resampler.h"
#if ACL_PROFILE_AUTOMOTIVE
#include "hosts/cal/cal.h"  // Gate G1.5b: Car App Library template host
#include "hosts/media/media_bridge.h"  // Gate G1.5a: headless media bridge (automotive)
#endif

// wm/present.h declares the presenter only with the GPU present path built;
// GlWaylandSession below keeps a pointer to one in every configuration.
namespace acl::wm {
class IPresenter;
}  // namespace acl::wm

namespace acl::runtime {
namespace {

constexpr std::string_view kTag = "acl.runtime.jvm";

// ── AAssetManager provider (libandroid's NDK AAsset* -> the app APK)
// ────────────────────────── Flutter's engine loads its Dart kernel, snapshots,
// and flutter_assets through the NDK AAssetManager. Those live in the APK; back
// them with a4l's pkg, which owns the inflate. The ndk bridge
// (set_asset_provider) restores glibc %fs before calling in, so plain
// pkg/allocator use is safe here. The APK is opened lazily on the first asset
// and cached (Flutter reads a handful).
std::mutex g_asset_apk_mtx;
std::string g_asset_apk_path;
std::optional<acl::pkg::Apk> g_asset_apk;
bool g_asset_apk_tried = false;

int acl_pkg_asset_open(void* /*user*/,
                       const char* name,
                       void** out_buf,
                       long* out_len) {
  if (name == nullptr || out_buf == nullptr || out_len == nullptr)
    return 0;
  std::lock_guard<std::mutex> lk(g_asset_apk_mtx);
  if (!g_asset_apk && !g_asset_apk_tried) {
    g_asset_apk_tried = true;
    if (!g_asset_apk_path.empty()) {
      acl::pkg::ZipError ze;
      g_asset_apk = acl::pkg::Apk::open(g_asset_apk_path, ze);
      if (!g_asset_apk)
        log::w(kTag, "AAssetManager: cannot open APK {} ({})", g_asset_apk_path,
               ze.message);
    }
  }
  if (!g_asset_apk)
    return 0;
  // AAssetManager_open names are relative to the APK's assets/ directory.
  std::string entry = "assets/";
  entry += name;
  acl::pkg::ZipError ze;
  std::optional<std::vector<std::uint8_t>> bytes = g_asset_apk->read(entry, ze);
  if (std::getenv("ACL_ASSET_DIAG") != nullptr)
    log::i(kTag, "AAsset open '{}' -> {}", entry,
           bytes ? std::to_string(bytes->size()) : std::string("MISS"));
  if (!bytes)
    return 0;  // no such asset — a normal miss (not every open hits)
  void* buf = std::malloc(bytes->empty() ? 1 : bytes->size());
  if (buf == nullptr)
    return 0;
  if (!bytes->empty())
    std::memcpy(buf, bytes->data(), bytes->size());
  *out_buf = buf;
  *out_len = static_cast<long>(bytes->size());
  return 1;
}
void acl_pkg_asset_free(void* /*user*/, void* buf) {
  std::free(buf);
}

#if ACL_HAVE_GL
// The single active GLSurfaceView present session (Stage 3): the wayland GL
// device on a4l's wl_display, the toplevel wl_surface the app's GLThread
// renders GL into, and the resulting GL window. Populated by
// present_glsurfaceview when a GLSurfaceView app presents; read by the EGLImpl
// get_display / create_window_surface hooks (which run on the app's GLThread).
// File-scope so the captureless-lambda hooks in load_acl_egl10 can reach it.
struct GlPresentSession {
  std::unique_ptr<gfx::GlDevice> device;  // wayland device on a4l's wl_display
  void* wl_surface = nullptr;             // the toplevel wl_surface (borrowed)
  std::unique_ptr<gfx::GlWindow>
      window;        // the app's GL window (one; fullscreen first cut)
  int w = 0, h = 0;  // the GL surface size (= the toplevel size)
  // The app's GLThread calls eglGetDisplay EARLY (during onCreate, before a4l's
  // present sets up the wayland device). get_display blocks on this until
  // present publishes the device, so the app's context is created on the SAME
  // device as its window surface (else eglMakeCurrent EGL_BAD_MATCH). Published
  // by present_glsurfaceview's configure hook.
  std::mutex mtx;
  std::condition_variable cv;
  bool ready = false;
  // Set once a4l commits to Skia present (nOpen): there is NO GLSurfaceView on
  // the toplevel, so no wayland GL session will ever be published. A
  // TextureView's GLThread parked in get_display can then stop waiting
  // immediately and take the gbm fallback, instead of blocking the full 10s
  // timeout.
  bool no_gl_session = false;
  // A run with no window (run_background), for which no_gl_session is set from
  // its start. It may come to show an Activity, and that one may be GL's.
  bool no_window = false;
  // The app's engine is Flutter's, which shows other views among its own
  // picture (a web page, a map): they are drawn by the View-tree present only,
  // and its display cannot be changed for that one's later. So there is never
  // a GL session. Set as its library is loaded, before it asks for a display.
  bool views_with_engine = false;
  // Whoever publishes a session, with the lock held.
  void published() {
    if (no_window)
      no_gl_session = no_window = false;
    ready = true;
  }
  // A --split child (ADR-0009 C3): there is no wl_surface in this process.
  // The window is a gbm surface on `device`, and each swapped buffer goes to
  // the broker through `split_presenter` (owned by the PresentSession).
  std::atomic<bool> split{false};
  wm::IPresenter* split_presenter = nullptr;
  std::vector<std::uint64_t> split_modifiers;  // what the compositor imports
  // Which of the presenter's slots holds window buffer i, or -1 if the
  // buffer is not with the broker.
  int slot_of[4] = {-1, -1, -1, -1};
  // Held for the whole of a split swap, and by the close that takes the
  // presenter away, so that a swap in progress on a render thread never
  // outlives the presenter it is talking to. Taken before `mtx`.
  std::mutex split_swap_mtx;
};
GlPresentSession g_gl_session;

// Whether the app is on the View-tree present: its views are drawn to the
// toplevel, and a GL view of its own is a plane under them (GlPlane). Set
// when that present opens. A GL session can exist all the same: native EGL
// that starts before the present is chosen, a WebView's, gets one made in
// place (see nhooks.get_display).
bool acl_view_tree_present() {
  std::lock_guard<std::mutex> lk(g_gl_session.mtx);
  return g_gl_session.no_gl_session;
}
// The headless gbm GL device: a4l's fallback for GL that isn't a GLSurfaceView
// on the toplevel wl_surface — the checkGL20 probe, and the offscreen producer
// for a TextureView's SurfaceTexture. Lazily created on first use (non-GL apps
// pay nothing) and shared, so the app's context (from get_display) and its
// SurfaceTexture window are on the SAME EGLDisplay (else eglMakeCurrent
// EGL_BAD_MATCH). Never destroyed (process-lifetime).
gfx::GlDevice* acl_fallback_gbm_device() {
  static std::unique_ptr<gfx::GlDevice> dev = [] {
    std::string err;
    auto d = gfx::GlDevice::CreateGbm(&err);
    if (!d)
      log::w(kTag, "egl10: fallback gbm GL device unavailable: {}", err);
    return d;
  }();
  return dev.get();
}
// Offscreen GL windows backing TextureView SurfaceTextures (the producer
// surfaces from eglCreateWindowSurfaceTexture), keyed by EGLSurface so the swap
// hook can find the window + consumer for a given surface. Kept alive for the
// process; the app's GLThread renders + swaps into them. Guarded because
// create/swap run on app GLThreads.
struct StProducer {
  std::unique_ptr<gfx::GlWindow> window;
  jlong st_handle =
      0;  // AclSurfaceTexture* (SurfaceTexture.mSurfaceTexture) to feed
  std::vector<std::uint8_t> readback;  // reused RGBA readback scratch
};
std::mutex g_st_gl_mtx;
std::map<void*, StProducer> g_st_gl_producers;  // EGLSurface -> producer
// The producer whose surface the app destroyed last (st_surface_destroyed). Its
// window and buffers are kept until the next one goes: the driver can hold a
// destroyed surface while a context is still bound to it.
std::map<void*, StProducer>::node_type g_st_gl_retired;
// A SurfaceTexture's handle by the native object of a Surface made on it (new
// Surface(surfaceTexture)): a GL window made on that Surface feeds the texture
// by its handle. Under g_st_gl_mtx.
std::map<jlong, jlong> g_st_handle_by_surface;
// The SurfaceTexture itself, weakly, for what must not read one that has gone.
std::map<jlong, jweak> g_st_weak_by_surface;
// graphics_jni feed seam (dlsym'd once; the graphics lib is dlopen'd, resolved
// via RTLD_DEFAULT).
using StSetPixelsFn = void (*)(jlong, const void*, int, int, int);
using StDefaultSizeFn = bool (*)(jlong, int*, int*);
StSetPixelsFn st_set_pixels() {
  static auto f = reinterpret_cast<StSetPixelsFn>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_surfacetexture_set_pixels"));
  return f;
}
StDefaultSizeFn st_default_size() {
  static auto f = reinterpret_cast<StDefaultSizeFn>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_surfacetexture_default_size"));
  return f;
}
// The id graphics_jni gives a live SurfaceTexture, to send it frames by: a
// handle can come back as a new SurfaceTexture's, an id cannot. 0 when the
// graphics library has no ids.
jlong st_id_of(jlong st_handle) {
  using StIdFn = jlong (*)(jlong);
  static const auto f = reinterpret_cast<StIdFn>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_surfacetexture_id"));
  return f != nullptr && st_handle != 0 ? f(st_handle) : 0;
}
// SurfaceTexture.mSurfaceTexture (the AclSurfaceTexture* the graphics_jni
// natives stashed).
jlong st_handle_of(JNIEnv* env, jobject surface_texture) {
  if (surface_texture == nullptr)
    return 0;
  static jfieldID fid = nullptr;
  if (fid == nullptr) {
    if (jclass c = env->FindClass("android/graphics/SurfaceTexture")) {
      fid = env->GetFieldID(c, "mSurfaceTexture", "J");
      env->DeleteLocalRef(c);
    }
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
  }
  return fid != nullptr ? env->GetLongField(surface_texture, fid) : 0;
}
// Read back a SurfaceTexture producer window's just-rendered frame and feed it
// to the consumer, then swap the gbm surface. Returns true if `egl_surface` is
// a producer (handled), false otherwise. Runs on whatever thread swaps: the
// app's Java GLThread (EGL10 path) or a GL donor thread (native EGL path) — in
// both the app's GL context is current on the caller, so glReadPixels reads the
// finished back buffer. The GlWindow::swap does the gbm lock/release dance
// Mesa's raw swap would skip.
extern "C" void acl_gl_run_on_donor(void (*fn)(void*),
                                    void* arg);  // bionic_runtime.cpp
extern "C" int acl_gl_native_wired(void);        // bionic_runtime.cpp
extern "C" void acl_sensor_kbd_tilt(float nx,
                                    float ny);  // svc/sensor (ACL_TILT_KEYS)
bool st_readback_and_swap(void* egl_surface) {
  gfx::GlWindow* win = nullptr;
  std::vector<std::uint8_t>* buf = nullptr;
  jlong st = 0;
  {
    std::lock_guard<std::mutex> lk(g_st_gl_mtx);
    auto it = g_st_gl_producers.find(egl_surface);
    if (it == g_st_gl_producers.end())
      return false;
    win = it->second.window.get();
    buf = &it->second.readback;
    st = it->second.st_handle;
  }
  std::string err;
  auto feed = st_set_pixels();
  if (win == nullptr || st == 0 || feed == nullptr)
    return true;
  // Swap the gbm surface on the app's native-GL DONOR %fs: the app renders in
  // native GL (context current on the donor), but this hook may run on the ART
  // glibc %fs (Java eglSwapBuffers), where the context is NOT current and
  // eglSwapBuffers would present an empty buffer. Only the swap needs the donor
  // %fs; the CPU gbm-map read + the feed (which JNI-calls onFrameAvailable)
  // must stay on the real thread %fs, or ART's stack-bounds check aborts.
  // acl_gl_run_on_donor is a no-op-route (falls back to a direct call) when
  // already on a donor %fs (the native swap path).
  struct SwapArg {
    gfx::GlWindow* win;
    std::string* err;
  } sa{win, &err};
  acl_gl_run_on_donor(
      +[](void* p) {
        auto* a = static_cast<SwapArg*>(p);
        a->win->swap(nullptr, a->err);
      },
      &sa);
  // Read the PRESENTED buffer by CPU-mapping it (%fs/context-independent) —
  // falls back to glReadPixels.
  bool ok = win->read_front_rgba(buf, &err) || win->read_rgba(buf, &err);
  if (ok && !buf->empty()) {
    struct FeedArg {
      StSetPixelsFn feed;
      jlong st;
      const void* rgba;
      int w, h;
    } fa{feed, st, buf->data(), win->width(), win->height()};
    acl_gl_run_off_donor(
        +[](void* p) {
          const auto* a = static_cast<const FeedArg*>(p);
          a->feed(a->st, a->rgba, a->w, a->h, a->w * 4);
        },
        &fa);
    static bool once = false;
    if (!once) {
      once = true;
      log::i(kTag, "SurfaceTexture: producer feed live ({}x{})", win->width(),
             win->height());
      if (const char* p = std::getenv(
              "ACL_ST_DUMP")) {  // dev: dump one fed RGBA frame for inspection
        if (FILE* f = std::fopen(p, "wb")) {
          std::fwrite(buf->data(), 1, buf->size(), f);
          std::fclose(f);
        }
      }
    }
  } else if (!err.empty()) {
    log::w(kTag, "egl: SurfaceTexture readback failed: {}", err);
  }
  return true;
}
// The app is destroying `egl_surface`. If it is a producer's, the window gives
// the handle up: the driver may give the same one to the next surface it makes,
// and the window of the old one, going later, would destroy the new. A
// TextureView that is being resized gets a new surface for each size.
void st_surface_destroyed(void* egl_surface) {
  std::map<void*, StProducer>::node_type before;  // destroyed with no lock held
  std::lock_guard<std::mutex> lk(g_st_gl_mtx);
  auto node = g_st_gl_producers.extract(egl_surface);
  if (node.empty())
    return;
  node.mapped().window->surrender_egl_surface();
  before = std::exchange(g_st_gl_retired, std::move(node));
}
// The handle of the SurfaceTexture whose Surface `window` is, an ANativeWindow
// native code has. 0 for any other, and for a texture that has gone: its handle
// may be another's by now, its id is not.
jlong st_handle_of_window(const void* window) {
  const jlong native = reinterpret_cast<jlong>(window);
  const jlong id = image_reader_texture_of(native);
  if (id == 0)
    return 0;
  std::lock_guard<std::mutex> lk(g_st_gl_mtx);
  const auto it = g_st_handle_by_surface.find(native);
  return it != g_st_handle_by_surface.end() && st_id_of(it->second) == id
             ? it->second
             : 0;
}
// eglCreateWindowSurface on a SurfaceTexture, or on a Surface made on one.
// `st` is the texture's handle. EGL_NO_SURFACE on failure.
EGLSurface make_st_producer_surface(jlong st, EGLConfig config) {
  // A TextureView's SurfaceTexture producer: an OFFSCREEN gbm GL window on
  // the fallback device — the SAME device the app's GLThread got its
  // EGLDisplay/context from, so eglMakeCurrent matches. Sized to the
  // SurfaceTexture's default buffer size (= the TextureView's WxH, so no
  // aspect distortion), falling back to the toplevel. The app's GLThread
  // renders + swaps into it; the swap hook reads each frame back and feeds
  // the SurfaceTexture consumer.
  gfx::GlDevice* dev = acl_fallback_gbm_device();
  if (dev == nullptr) {
    log::w(kTag, "egl10: SurfaceTexture GL surface: no gbm device");
    return EGL_NO_SURFACE;
  }
  int w = g_gl_session.w > 0 ? g_gl_session.w : 1080;
  int h = g_gl_session.h > 0 ? g_gl_session.h : 1920;
  if (auto sz = st_default_size(); sz != nullptr && st != 0) {
    int dw = 0, dh = 0;
    if (sz(st, &dw, &dh) && dw > 0 && dh > 0) {
      w = dw;
      h = dh;
    }
  }
  std::string err;
  auto win = dev->make_window(w, h, nullptr, {}, &err, config);
  if (!win) {
    log::w(kTag, "egl10: SurfaceTexture GL make_window failed: {}", err);
    return EGL_NO_SURFACE;
  }
  auto* egl = static_cast<EGLSurface>(win->egl_surface());
  {
    std::lock_guard<std::mutex> lk(g_st_gl_mtx);
    g_st_gl_producers[egl] = StProducer{std::move(win), st, {}};
  }
  log::i(kTag,
         "egl10: eglCreateWindowSurfaceTexture -> offscreen gbm GL window "
         "{}x{} (st={:#x} egl={})",
         w, h, static_cast<std::uintptr_t>(st), egl);
  return egl;
}

// ── A GL SurfaceView under the view tree ────────────────────────────────────
// An app on the View-tree present whose engine draws GL into a SurfaceView
// that sits under its other views: a map (Waze), a game board. The window is
// not the GL surface, as it is for an app whose first Activity is one, and
// the view is not a video. HostBootstrap.maybeInjectGlPlane gives the view
// its surface and says where it is (nSetGlPlane); the app's
// eglCreateWindowSurface then gets an offscreen gbm window of that size, and
// each eglSwapBuffers puts the swapped buffer on the plane under the
// toplevel, the one a video is shown on, through the hole the view punches.
struct GlPlane {
  std::mutex mtx;
  // The view's place in the window. No size: there is no such view now.
  // Atomic: the present thread sets them every frame and must not wait for a
  // swap, and ANativeWindow_getWidth and _getHeight read the size with no
  // lock (their caller may be on a bionic thread pointer).
  std::atomic<int> x{0}, y{0}, w{0}, h{0};
  // The view asks to be over its window (setZOrderOnTop): its plane is
  // stacked over the app's surface. And it asked for a format with alpha
  // (SurfaceHolder.setFormat): what it leaves clear is clear on the plane.
  std::atomic<bool> on_top{false}, alpha{false};
  // What the compositor takes on a plane, for a window with and without
  // alpha. Filled on the present thread, where the presenter can be asked.
  std::vector<std::uint64_t> mods_xrgb, mods_argb;
  // The window the app's EGLSurface is. Replaced when the app makes another;
  // not destroyed when the view goes, since the app's render thread may be
  // drawing into it then.
  std::unique_ptr<gfx::GlWindow> window;
  // Windows drawn into and not shown: one another took the plane from while
  // its surface was still held, and one made for a Surface that is no view's.
  // Each goes when its surface has been destroyed and the next window is
  // made.
  std::vector<std::unique_ptr<gfx::GlWindow>> retired;
  std::chrono::steady_clock::time_point last_swap{};
  bool told_live = false;
  acl::runtime::PlaneStats stats;  // ACL_FRAME_STATS
};
GlPlane g_gl_plane;

// Before the presenter goes: no frame of another process reaches it after.
void end_plane_surface() {
  plane_surface_end(0);
}

// A camera's pictures as the images of the YUV_420_888 reader `surface` is
// of. Empty for any other surface.
acl::svc::camera::ReaderFeed camera_reader_feed(JNIEnv* env, jobject surface) {
  ByteReader to = image_reader_bytes(env, surface);
  if (!to.push || to.format != 0x23)
    return {};
  return [push = std::move(to.push)](const acl::svc::camera::Picture& pic,
                                     std::int64_t ts) {
    auto image = std::make_unique<ImageBytes>();
    const std::size_t w = pic.width, luma = w * pic.height, chroma = luma / 2;
    image->width = pic.width;
    image->height = pic.height;
    image->format = 0x23;
    image->timestamp = ts;
    image->data.resize(luma + chroma);
    std::uint8_t* y = image->data.data();
    acl::svc::camera::to_nv12(pic, y, w, y + luma, w);
    const int stride = static_cast<int>(w);
    // Cb and Cr share their rows, as most devices have them.
    image->planes = {{0, luma, stride, 1},
                     {luma, chroma - 1, stride, 2},
                     {luma + 1, chroma - 1, stride, 2}};
    push(std::move(image));
  };
}

// The producer's end of a socket for the Surface that holds `handle`: the
// SurfaceView's on the plane, one another process gave this one, or a
// SurfaceTexture's. -1 for any other.
int export_surface(jlong handle) {
  int fd = plane_surface_export(handle);
  if (fd < 0)
    fd = remote_surface_forward(reinterpret_cast<void*>(handle));
  if (fd < 0)
    fd = texture_surface_export(
        surface_texture_feed(image_reader_texture_of(handle)));
  return fd;
}

// Surface.nativeWriteToParcel: int 1 and the producer's end of a socket, or
// int 0.
void JNICALL surface_write_to_parcel(JNIEnv* env,
                                     jclass,
                                     jlong handle,
                                     jobject parcel) {
  jclass pc = env->FindClass("android/os/Parcel");
  jclass pfd = env->FindClass("android/os/ParcelFileDescriptor");
  if (pc == nullptr || pfd == nullptr)
    return;  // with its exception
  const int fd = export_surface(handle);
  env->CallVoidMethod(parcel, env->GetMethodID(pc, "writeInt", "(I)V"),
                      static_cast<jint>(fd >= 0 ? 1 : 0));
  if (fd < 0)
    return;
  jobject owned = env->CallStaticObjectMethod(
      pfd,
      env->GetStaticMethodID(pfd, "adoptFd",
                             "(I)Landroid/os/ParcelFileDescriptor;"),
      static_cast<jint>(fd));
  if (owned == nullptr) {
    ::close(fd);
    return;
  }
  // The Parcel takes a descriptor of its own.
  jobject raw = env->CallObjectMethod(
      owned,
      env->GetMethodID(pfd, "getFileDescriptor", "()Ljava/io/FileDescriptor;"));
  if (raw != nullptr && env->ExceptionCheck() == JNI_FALSE)
    env->CallVoidMethod(parcel,
                        env->GetMethodID(pc, "writeFileDescriptor",
                                         "(Ljava/io/FileDescriptor;)V"),
                        raw);
  jthrowable thrown = env->ExceptionOccurred();
  env->ExceptionClear();
  env->CallVoidMethod(owned, env->GetMethodID(pfd, "close", "()V"));
  env->ExceptionClear();
  if (thrown != nullptr)
    env->Throw(thrown);
}

// Surface.nativeReadFromParcel: what mNativeObject is to be.
jlong JNICALL surface_read_from_parcel(JNIEnv* env,
                                       jclass,
                                       jlong,
                                       jobject parcel) {
  jclass pc = env->FindClass("android/os/Parcel");
  jclass pfd = env->FindClass("android/os/ParcelFileDescriptor");
  if (pc == nullptr || pfd == nullptr)
    return 0;
  if (env->CallIntMethod(parcel, env->GetMethodID(pc, "readInt", "()I")) != 1)
    return 0;
  jobject owned = env->CallObjectMethod(
      parcel, env->GetMethodID(pc, "readFileDescriptor",
                               "()Landroid/os/ParcelFileDescriptor;"));
  if (owned == nullptr || env->ExceptionCheck() == JNI_TRUE)
    return 0;
  const jint fd =
      env->CallIntMethod(owned, env->GetMethodID(pfd, "detachFd", "()I"));
  install_surface_windows(env);
  return env->ExceptionCheck() == JNI_TRUE ? 0 : remote_surface_adopt(fd);
}

// The window `egl_surface` is, on the plane or retired; null if neither.
// Under g_gl_plane.mtx.
gfx::GlWindow* gl_plane_window_of(void* egl_surface) {
  if (egl_surface == nullptr)
    return nullptr;
  if (g_gl_plane.window != nullptr &&
      g_gl_plane.window->egl_surface() == egl_surface)
    return g_gl_plane.window.get();
  for (const auto& w : g_gl_plane.retired)
    if (w->egl_surface() == egl_surface)
      return w.get();
  return nullptr;
}

// eglCreateWindowSurface for the view. EGL_NO_SURFACE when there is no such
// view, or the window cannot be made.
EGLSurface make_gl_plane_surface(EGLConfig config) {
  std::lock_guard<std::mutex> lk(g_gl_plane.mtx);
  const int w = g_gl_plane.w.load(), h = g_gl_plane.h.load();
  if (w <= 0 || h <= 0)
    return EGL_NO_SURFACE;
  gfx::GlDevice* dev = acl_fallback_gbm_device();
  if (dev == nullptr)
    return EGL_NO_SURFACE;
  EGLint alpha = 0;
  eglGetConfigAttrib(static_cast<EGLDisplay>(dev->egl_display()), config,
                     EGL_ALPHA_SIZE, &alpha);
  // The window before goes first, with its buffers. An engine makes the
  // view's window again when the view is given its size, and has destroyed the
  // first by then: kept until the new one existed, the old window still named
  // a handle that the driver had by then given to the new surface.
  // One whose surface the engine still holds is not that: it is drawn into
  // still. It is kept, off the plane, until its owner destroys the surface.
  // Destroyed here, its owner went on swapping a surface that was gone, an
  // error a frame with no wait between them.
  std::erase_if(g_gl_plane.retired,
                [](const auto& w) { return w->egl_surface() == nullptr; });
  if (g_gl_plane.window != nullptr &&
      g_gl_plane.window->egl_surface() != nullptr) {
    log::w(kTag,
           "egl10: a second window for the SurfaceView while the first is "
           "still drawn into; the first is kept off the plane");
    g_gl_plane.retired.push_back(std::move(g_gl_plane.window));
  }
  g_gl_plane.window.reset();
  std::string err;
  auto win = dev->make_window(
      w, h, nullptr, alpha > 0 ? g_gl_plane.mods_argb : g_gl_plane.mods_xrgb,
      &err, config);
  if (!win) {
    log::w(kTag, "egl10: a {}x{} window for the SurfaceView failed: {}", w, h,
           err);
    return EGL_NO_SURFACE;
  }
  auto* egl = static_cast<EGLSurface>(win->egl_surface());
  g_gl_plane.window = std::move(win);
  g_gl_plane.told_live = false;
  g_gl_plane.stats.restart();
  log::i(kTag,
         "egl10: eglCreateWindowSurface -> a {}x{} offscreen window, shown on "
         "the plane under the view tree",
         w, h);
  return egl;
}

// The engine is destroying `egl_surface`. If it is the view's window, the
// window gives the handle up: the driver may give the same one to the next
// surface it makes, and a window that still named it would take that surface's
// swaps for its own and destroy it in its place later. The window itself, and
// its buffers, stay until the view's next window is made: the driver can hold
// a destroyed surface while a context is still bound to it.
void gl_plane_surface_destroyed(void* egl_surface) {
  std::lock_guard<std::mutex> lk(g_gl_plane.mtx);
  if (gfx::GlWindow* w = gl_plane_window_of(egl_surface))
    w->surrender_egl_surface();
}

// The windows of an engine's surfaces on ImageReaders. What is drawn into one
// goes to its reader as it is; the buffer is the engine's again when the
// reader's Image is closed. Each window goes when its surface has been
// destroyed and the next is made.
struct ReaderWindow {
  // The buffers the reader is done with. Shared with the frames it holds,
  // which may outlive the window.
  struct Done {
    std::mutex mu;
    std::condition_variable cv;
    std::vector<int> buffers;
  };
  std::unique_ptr<gfx::GlWindow> window;
  const void* reader = nullptr;  // for image_reader_window_queue
  jlong texture = 0;             // or a SurfaceTexture's id
  std::shared_ptr<Done> done = std::make_shared<Done>();
  bool told = false;

  void take_back() {
    std::vector<int> buffers;
    {
      std::lock_guard<std::mutex> lk(done->mu);
      buffers.swap(done->buffers);
    }
    for (const int i : buffers)
      window->release_buffer(i);
  }
};
std::mutex g_reader_windows_mu;
std::vector<std::shared_ptr<ReaderWindow>> g_reader_windows;

std::shared_ptr<ReaderWindow> reader_window_of(const void* egl_surface) {
  std::lock_guard<std::mutex> lk(g_reader_windows_mu);
  for (const auto& w : g_reader_windows)
    if (egl_surface != nullptr && w->window->egl_surface() == egl_surface)
      return w;
  return nullptr;
}

void reader_window_destroyed(void* egl_surface) {
  if (const auto w = reader_window_of(egl_surface))
    w->window->surrender_egl_surface();
}

// A frame drawn for a SurfaceTexture, as it is: what the texture is given of a
// decoder. `done` runs once, when the texture has let go of it, or at once.
void send_to_texture(jlong texture,
                     const gfx::DmabufFrame& frame,
                     std::function<void()> done) {
  struct StFrame {  // tools/aosp/graphics_jni/st_frame.h, AclStFrame
    int fd;
    std::uint32_t width, height, stride, offset, drm_format;
    std::uint64_t modifier;
  };
  using SetFrameFn =
      void (*)(jlong, const StFrame*, jlong, void (*)(void*), void*);
  static const auto set = reinterpret_cast<SetFrameFn>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_surfacetexture_set_frame"));
  if (set == nullptr) {
    done();
    return;
  }
  struct Arg {
    jlong texture;
    StFrame f;
    jlong ts;
    std::function<void()>* done;
  } a{texture,
      {frame.fd, frame.width, frame.height, frame.stride(), frame.offset(),
       frame.drm_format, frame.modifier},
      static_cast<jlong>(std::chrono::steady_clock::now().time_since_epoch() /
                         std::chrono::nanoseconds(1)),
      new std::function<void()>(std::move(done))};
  // It tells the texture's listener through Java.
  acl_gl_run_off_donor(
      +[](void* p) {
        const auto* arg = static_cast<const Arg*>(p);
        set(
            arg->texture, &arg->f, arg->ts,
            +[](void* d) {
              const std::unique_ptr<std::function<void()>> f(
                  static_cast<std::function<void()>*>(d));
              (*f)();
            },
            arg->done);
      },
      &a);
}

// eglSwapBuffers on such a surface, with its context current. False for any
// other.
bool reader_window_swap(void* egl_surface) {
  const std::shared_ptr<ReaderWindow> w = reader_window_of(egl_surface);
  if (w == nullptr)
    return false;
  w->take_back();
  gfx::DmabufFrame frame;
  std::string err;
  if (!w->window->swap(&frame, &err)) {
    if (!std::exchange(w->told, true))
      log::w(kTag, "a swap for {} failed: {}",
             w->texture != 0 ? "a SurfaceTexture" : "an ImageReader", err);
    return true;
  }
  if (frame.fd < 0)
    return true;  // a window of the session's own display; see make_window
  // An engine's layer over a web page is clear where the page is to be seen.
  if (w->window->has_alpha()) {
    static constexpr std::uint32_t kXrgb = 0x34325258, kArgb = 0x34325241,
                                   kXbgr = 0x34324258, kAbgr = 0x34324241;
    if (frame.drm_format == kXrgb)
      frame.drm_format = kArgb;
    else if (frame.drm_format == kXbgr)
      frame.drm_format = kAbgr;
  }
  const int index = frame.buffer_index;
  const auto give_back = [done = w->done, index] {
    {
      std::lock_guard<std::mutex> lk(done->mu);
      done->buffers.push_back(index);
    }
    done->cv.notify_all();
  };
  ::AHardwareBuffer* ahb = nullptr;
  if (w->texture != 0) {
    send_to_texture(w->texture, frame, give_back);
  } else if (ahb = gfx::ahb_import(frame);
             ahb == nullptr ||
             !image_reader_window_queue(w->reader, ahb, give_back)) {
    if (ahb != nullptr)
      gfx::ahb_release(ahb);
    w->window->release_buffer(index);
  }
  // The next frame needs a buffer. Bounded: the app may be hidden, and take
  // no more images.
  const auto until =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
  for (w->take_back(); !w->window->has_free_buffer(); w->take_back()) {
    std::unique_lock<std::mutex> lk(w->done->mu);
    if (!w->done->cv.wait_until(lk, until,
                                [&] { return !w->done->buffers.empty(); }))
      break;
  }
  return true;
}

// The same for the GL present session's window, on the toplevel. An engine that
// destroyed it and made another surface before its next window lost that one:
// a Flutter app ended with EGL_BAD_SURFACE as it opened a web page.
void gl_session_surface_destroyed(void* egl_surface) {
  std::lock_guard<std::mutex> lk(g_gl_session.mtx);
  if (egl_surface != nullptr && g_gl_session.window != nullptr &&
      g_gl_session.window->egl_surface() == egl_surface)
    g_gl_session.window->surrender_egl_surface();
}

// The GL present session's window (a GLSurfaceView's, on the toplevel) in an
// app whose native code has the bionic GL forwarders: Java's EGL makes the
// context current there and the app's native code draws with it (Zwift asks
// glGetString first and crashes on a null). Native GL looks for the context on
// the thread's donor, so it is bound there. A --split child's window is
// swapped on the GL thread's own thread pointer (split_gl_swap) and is left
// alone. An app that loads its GL library after the context is current is
// routed when it loads (egl_app_route_current_to_native_gl).
bool is_gl_present_native_surface(void* egl_surface) {
  if (egl_surface == nullptr || acl_gl_native_wired() == 0)
    return false;
  std::lock_guard<std::mutex> lk(g_gl_session.mtx);
  return !g_gl_session.split && g_gl_session.window != nullptr &&
         g_gl_session.window->egl_surface() == egl_surface;
}

bool is_gl_plane_surface(void* egl_surface) {
  std::lock_guard<std::mutex> lk(g_gl_plane.mtx);
  return gl_plane_window_of(egl_surface) != nullptr;
}

// ACL_FRAME_STATS: one swap of the window on the plane. Under g_gl_plane.mtx.
void gl_plane_stats(std::chrono::steady_clock::time_point begin,
                    std::chrono::steady_clock::time_point swapped,
                    std::chrono::steady_clock::time_point returned) {
  const auto ns = [](std::chrono::steady_clock::time_point t) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            t.time_since_epoch())
            .count());
  };
  std::int64_t shown = -1;
#if ACL_HAVE_VULKAN && ACL_HAVE_WCS
  if (const auto p = wm::active_video_presenter())
    shown = p->video_shown();
#endif
  const auto r = g_gl_plane.stats.add(ns(begin), ns(swapped), ns(returned),
                                      shown, /*refresh_ns=*/0);
  if (!r)
    return;
  log::i(kTag,
         "plane-stats: {} frames at {:.1f}/s, interval p50 {:.1f}ms p99 "
         "{:.1f}ms max {:.1f}ms, {} late; app {:.1f}ms, swap {:.1f}ms, wait "
         "{:.1f}ms avg; {} swapped, {} committed, {} pauses",
         acl::runtime::PlaneStats::kFrames, r->fps, r->p50_ms, r->p99_ms,
         r->max_ms, r->late, r->app_ms, r->swap_ms, r->wait_ms, r->swaps,
         r->shown, r->pauses);
}

// eglSwapBuffers for the view's window. False if `egl_surface` is not it.
// Runs on the app's render thread. The swap is made where the context is
// bound, the GL donor thread pointer: a swap from the app's native code is
// already there (`on_donor`), and one from Java EGL10 is taken there (see
// _eglMakeCurrent). A window's swap on Android waits for the display once
// the queue is full; an offscreen one returns at once, so the thread is held
// to one swap a refresh here.
bool gl_plane_swap(void* egl_surface, bool on_donor) {
  using Clock = std::chrono::steady_clock;
  constexpr std::chrono::microseconds kRefresh{16667};
  static const bool frame_stats = std::getenv("ACL_FRAME_STATS") != nullptr;
  static const acl::runtime::PlaneDump dump(std::getenv("ACL_GPU_DUMP"),
                                            std::getenv("ACL_GPU_DUMP_ON"));
  Clock::time_point due, begin, swapped;
  bool timed = false;
  std::vector<std::uint8_t> dumped;  // ACL_GPU_DUMP: the frame, if asked for
  int dump_w = 0, dump_h = 0;
  {
    std::lock_guard<std::mutex> lk(g_gl_plane.mtx);
    gfx::GlWindow* win = gl_plane_window_of(egl_surface);
    if (win == nullptr)
      return false;
    // A retired window is drawn into and not shown.
    const bool shown = win == g_gl_plane.window.get();
    gfx::DmabufFrame frame{};
    std::string err;
    struct SwapArg {
      gfx::GlWindow* win;
      gfx::DmabufFrame* frame;
      std::string* err;
      std::vector<std::uint8_t>* dump;  // null: no dump of this frame
      bool ok;

      // The buffer in front is read, not the GL state the app left bound.
      void run() {
        ok = win->swap(frame, err);
        if (ok && dump != nullptr && !win->read_front_rgba(dump, err))
          dump->clear();
      }
    } sa{win, &frame, &err, shown && dump.due() ? &dumped : nullptr, false};
    begin = Clock::now();
    if (on_donor) {
      sa.run();
    } else {
      acl_gl_run_on_donor(
          +[](void* p) { static_cast<SwapArg*>(p)->run(); }, &sa);
    }
    dump_w = win->width();
    dump_h = win->height();
    swapped = Clock::now();
    timed = frame_stats && shown && sa.ok;
    if (!sa.ok) {
      static std::atomic<bool> told{false};
      if (!told.exchange(true))
        log::w(kTag, "egl10: the SurfaceView's swap failed: {}", err);
    } else if (const int w = g_gl_plane.w.load(), h = g_gl_plane.h.load();
               shown && w > 0 && h > 0) {
      // A window's frames are opaque (GlWindow::has_alpha). Over the app's
      // surface, a view that asked for alpha shows the app's views where it
      // is clear, as a surface over its window does on Android.
      constexpr std::uint32_t kDrmArgb8888 = 0x34325241;  // 'AR24'
      if (g_gl_plane.on_top.load() && g_gl_plane.alpha.load() &&
          win->has_alpha())
        frame.drm_format = kDrmArgb8888;
      // The presenter keeps its own reference to the buffer and shows it from
      // its own thread; the window owns `frame` until its next swap. A build
      // with GL but no Vulkan presenter (an arm64 board built without Skia)
      // has no plane to show them on, as when no presenter is active.
#if ACL_HAVE_VULKAN && ACL_HAVE_WCS
      if (const auto p = wm::active_video_presenter()) {
        p->present_video(frame, g_gl_plane.x.load(), g_gl_plane.y.load(), w, h);
        if (!g_gl_plane.told_live) {
          g_gl_plane.told_live = true;
          log::i(kTag,
                 "egl10: the SurfaceView's frames are on the plane ({}x{} "
                 "format 0x{:x} modifier 0x{:x})",
                 frame.width, frame.height, frame.drm_format, frame.modifier);
        }
      }
#endif  // ACL_HAVE_VULKAN && ACL_HAVE_WCS
    }
    if (sa.ok && sa.dump != nullptr && dumped.empty())
      log::w(kTag, "ACL_GPU_DUMP: the plane's frame was not read: {}", err);
    due = g_gl_plane.last_swap + kRefresh;
  }
  if (!dumped.empty()) {
    static std::atomic<bool> told{false};
    if (dump.every_frame() && !told.exchange(true))
      log::i(kTag,
             "ACL_GPU_DUMP: every frame on the plane is read back and "
             "written, which slows the app (ACL_GPU_DUMP_ON dumps one)");
    if (!dump.write(dumped, dump_w, dump_h))
      log::w(kTag, "ACL_GPU_DUMP: the plane's frame was not written");
  }
  if (due > Clock::now())
    std::this_thread::sleep_until(due);
  {
    std::lock_guard<std::mutex> lk(g_gl_plane.mtx);
    g_gl_plane.last_swap = Clock::now();
    if (timed)
      gl_plane_stats(begin, swapped, g_gl_plane.last_swap);
  }
  return true;
}

// The VM boot thread == the app main/UI thread. eglGetDisplay from HERE is the
// throwaway AndroidGraphics.checkGL20 probe (during onCreate, before present);
// it must NOT block for the wayland device (that only comes after onCreate) —
// only the app's separate GLThread blocks.
std::thread::id g_gl_main_thread;

#if ACL_GL_PRESENT
// The GL window of a --split child: a gbm surface whose buffers cross to the
// broker as dma-bufs. Called under g_gl_session.mtx.
std::unique_ptr<gfx::GlWindow> make_split_gl_window(void* config,
                                                    std::string* err) {
  auto win = g_gl_session.device->make_window(
      g_gl_session.w, g_gl_session.h, nullptr, g_gl_session.split_modifiers,
      err, config);
  if (win && !win->set_hold_buffers(true)) {
    *err = "the GL device cannot hold buffers for another process";
    win.reset();
  }
  // The previous window's buffers went with it; the broker still shows the
  // last of them until a new frame replaces it.
  for (int& slot : g_gl_session.slot_of)
    slot = -1;
  return win;
}

// eglSwapBuffers for the GL window of a --split child. Returns false if
// `egl_surface` is not that window. Single-process, Mesa's Wayland platform
// does three things inside the swap: it hands the finished buffer to the
// compositor, takes back the ones the compositor released, and blocks until
// the compositor wants another frame. Here the same three are done against
// the broker. Runs on whatever thread the app swaps on, with the app's
// context current.
bool split_gl_swap(void* egl_surface) {
  if (!g_gl_session.split)
    return false;  // set once, at session creation: no lock for the common no
  std::lock_guard<std::mutex> swapping(g_gl_session.split_swap_mtx);
  gfx::GlWindow* win = nullptr;
  wm::IPresenter* presenter = nullptr;
  {
    std::lock_guard<std::mutex> lk(g_gl_session.mtx);
    if (!g_gl_session.split || !g_gl_session.window ||
        g_gl_session.window->egl_surface() != egl_surface)
      return false;
    win = g_gl_session.window.get();
    presenter = g_gl_session.split_presenter;
  }
  if (presenter == nullptr)
    return true;  // the session is closing; nothing to show the frame on
  static constexpr int kSlots = 3;  // the presenter's ring

  // Take back what the compositor released: a slot the broker reports free
  // again. The driver may render into those buffers from here on.
  std::uint32_t free = 0;
  const auto take_back = [&] {
    free = presenter->free_mask();
    for (int& slot : g_gl_session.slot_of) {
      if (slot >= 0 && (free & (1u << slot)) != 0) {
        win->release_buffer(static_cast<int>(&slot - g_gl_session.slot_of));
        slot = -1;
      }
    }
  };
  take_back();

  gfx::DmabufFrame frame;
  std::string err;
  if (!win->swap(&frame, &err)) {
    static bool once = false;
    if (!std::exchange(once, true))
      log::w(kTag, "split GL: swap failed: {}", err);
    return true;
  }
  // Put the buffer in a free slot: the one of its own number if that is
  // free, so that a slot's wl_buffer in the broker keeps wrapping the same
  // dma-buf, else any. The broker builds a new wl_buffer when a slot's
  // buffer changes. With no slot free the frame is dropped and the loop kept
  // alive.
  const int i = frame.buffer_index;
  int slot = -1;
  if (i >= 0 && i < 4) {
    if (i < kSlots && (free & (1u << i)) != 0)
      slot = i;
    for (int k = 0; slot < 0 && k < kSlots; ++k) {
      if ((free & (1u << k)) != 0)
        slot = k;
    }
  }
  if (slot >= 0 && presenter->submit(frame, slot)) {
    g_gl_session.slot_of[i] = slot;
  } else {
    win->release_buffer(i);
    presenter->keepalive();
    static bool once = false;
    if (!std::exchange(once, true))
      log::w(kTag,
             "split GL: a frame was dropped (no free slot at the broker); "
             "further drops are not logged");
  }

  // Wait for the compositor to want the next frame, as a swap interval of
  // one does. Bounded: a hidden window gets no frame callbacks, and the app
  // must keep running.
  static constexpr int kWaitMs = 100;
  if (std::this_thread::get_id() != g_gl_main_thread) {
    presenter->wait_ready(kWaitMs);
  } else {
    // The looper that reads the broker's messages is this thread: read them
    // here.
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(kWaitMs);
    while (!presenter->ready() && !presenter->closed() &&
           std::chrono::steady_clock::now() < deadline) {
      pollfd pfd{presenter->fd(), POLLIN, 0};
      ::poll(&pfd, 1, 2);
      presenter->dispatch();
    }
  }
  // The app draws its next frame as soon as this returns, and the driver
  // needs a buffer for it. Mesa's surface has four; Qualcomm's has three,
  // and with the compositor holding two and the frame just sent the third
  // there is none until the compositor lets one go, which it does about when
  // it asks for the next frame. Drawn without one, the frame is lost at its
  // swap: every other frame, on that driver. So wait for the release, as a
  // Wayland EGL swap does. Bounded for the same reason as above.
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(kWaitMs);
  const bool on_main = std::this_thread::get_id() == g_gl_main_thread;
  for (take_back(); !win->has_free_buffer() && !presenter->closed() &&
                    std::chrono::steady_clock::now() < deadline;
       take_back()) {
    if (on_main) {
      pollfd pfd{presenter->fd(), POLLIN, 0};
      ::poll(&pfd, 1, 2);
      presenter->dispatch();
    } else {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  return true;
}
#endif  // ACL_GL_PRESENT

// A GL present session created EARLY (by the native-EGL get_display hook,
// during the Flutter engine's on-main-thread GL init inside onCreate) before
// PresentDriver.runGl -> nGlOpen runs. nGlOpen adopts it (attaches the decor
// View) instead of creating a second presenter. See create_gl_session_core +
// the get_display hook: this breaks the onCreate<->nGlOpen deadlock the newer
// Flutter engine triggers (it builds its GL environment + surface synchronously
// in onCreate, before the SurfaceView exists). Guarded by g_pending_gl_mtx;
// g_present_vm is the app's JavaVM.
struct PresentSession;  // fwd (defined below)
PresentSession* g_pending_gl_session = nullptr;
std::mutex g_pending_gl_mtx;
JavaVM* g_present_vm = nullptr;
std::string g_present_app_id;  // the app package (window title/app-id), for the
                               // pre-created session
#endif

// Bitmap.createBitmap(w, h) — the way BOTH framework layers spell it.
//
// The REAL android.graphics.Bitmap has no 2-arg overload: it is createBitmap(w,
// h, Config). a4l's shim grew a 2-arg convenience, so code written against the
// shim (this file) resolved it happily and then died on the real framework with
// a bare
//   NoSuchMethodError: no static method
//   Landroid/graphics/Bitmap;.createBitmap(II)...
// which ART turns into a process abort at its next check ("No pending exception
// expected"), because a failed GetStaticMethodID leaves the error PENDING — the
// same trap as a failed FindClass. So: ask for the real signature first, fall
// back to the shim's, and clear after a failed lookup rather than leaving a
// live exception behind. Returns nullptr on failure, with no pending exception.
jobject create_bitmap(JNIEnv* env, jclass bitmap_cls, jint w, jint h) {
  if (jclass config_cls = env->FindClass("android/graphics/Bitmap$Config");
      config_cls != nullptr) {
    jmethodID create = env->GetStaticMethodID(
        bitmap_cls, "createBitmap",
        "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;");
    jfieldID argb_f =
        create != nullptr
            ? env->GetStaticFieldID(config_cls, "ARGB_8888",
                                    "Landroid/graphics/Bitmap$Config;")
            : nullptr;
    if (create != nullptr && argb_f != nullptr) {
      jobject argb = env->GetStaticObjectField(config_cls, argb_f);
      jobject bmp = env->CallStaticObjectMethod(bitmap_cls, create, w, h, argb);
      env->DeleteLocalRef(config_cls);
      if (argb != nullptr)
        env->DeleteLocalRef(argb);
      if (env->ExceptionCheck() == JNI_TRUE) {
        log::w(kTag, "Bitmap.createBitmap({}x{}, ARGB_8888) threw", w, h);
        env->ExceptionDescribe();
        env->ExceptionClear();
        return nullptr;
      }
      if (bmp == nullptr)
        log::w(kTag, "Bitmap.createBitmap({}x{}) returned null", w, h);
      return bmp;
    }
    env->DeleteLocalRef(config_cls);
  }
  if (env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();  // no real API here: try the shim
  jmethodID create2 = env->GetStaticMethodID(bitmap_cls, "createBitmap",
                                             "(II)Landroid/graphics/Bitmap;");
  if (create2 == nullptr) {
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    log::w(kTag,
           "Bitmap.createBitmap: neither (II,Config) nor acl's (II) is on this "
           "classpath");
    return nullptr;
  }
  jobject bmp = env->CallStaticObjectMethod(bitmap_cls, create2, w, h);
  if (env->ExceptionCheck() == JNI_TRUE) {
    log::w(kTag, "Bitmap.createBitmap({}x{}) [acl shim 2-arg] threw", w, h);
    env->ExceptionDescribe();
    env->ExceptionClear();
    return nullptr;
  }
  return bmp;
}

// FindClass for a class a4l can do without — its own org.acl.internal.*
// helpers, which are absent whenever an app runs on the REAL framework boot
// classpath rather than a4l's staged one.
//
// A failed FindClass leaves a pending ClassNotFoundException behind. ART is not
// forgiving about that: the next time it checks (runtime.cc "No pending
// exception expected") it aborts the process, far from the lookup that caused
// it. So an optional lookup must always clear. Returns nullptr when the class
// is absent, with no pending exception either way.
jclass find_class_optional(JNIEnv* env, const char* name) {
  jclass c = env->FindClass(name);
  if (c == nullptr && env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();
  return c;
}

// ── NDK bionic native-library loading (ADR-5)
// ───────────────────────────────────────────────── Opt-in via
// ACL_BIONIC_LINKER/_SYSROOT/_STUB: route the app's bionic lib/<abi>/*.so
// through the in-process bionic loader (src/ndk/bionic_runtime), which drives
// their JNI_OnLoad across the two- libc %fs boundary. a4l's own glibc
// supplemental libs (e.g. soundpool) still load via dlopen + JNI_OnLoad. When
// the env is unset this is a no-op and ART's own nativeLoad is left in place.
#if ACL_HAVE_JNI
acl::ndk::BionicRuntime* g_ndk_rt = nullptr;
JavaVM* g_ndk_vm = nullptr;
// org.acl.internal.PresentDriver, kept from when its natives were registered.
// FindClass on a thread running an app's or the WebView's code looks in that
// code's class loader, which does not hold a4l's classes.
jclass g_present_driver_cls = nullptr;

// A thread's NDK ALooper was given its first fd (libandroid, through
// ndk::set_looper_used_hook). If the thread is a Java thread, PresentDriver
// has its Looper watch the ALooper; a thread with no Java Looper polls its
// ALooper itself and nothing is done.
void ndk_looper_used(int epoll_fd) {
  JNIEnv* env = nullptr;
  if (g_ndk_vm == nullptr ||
      g_ndk_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) !=
          JNI_OK ||
      env == nullptr)
    return;  // not attached to the VM: not a Java thread
  // Called from inside a native the thread is running: leave an exception it
  // may have pending as it was.
  jthrowable pending = env->ExceptionOccurred();
  if (pending != nullptr)
    env->ExceptionClear();
  if (g_present_driver_cls != nullptr) {
    if (jmethodID m = env->GetStaticMethodID(g_present_driver_cls,
                                             "watchThreadLooper", "(I)V"))
      env->CallStaticVoidMethod(g_present_driver_cls, m,
                                static_cast<jint>(epoll_fd));
  }
  if (env->ExceptionCheck())
    env->ExceptionClear();
  if (pending != nullptr) {
    env->Throw(pending);
    env->DeleteLocalRef(pending);
  }
}
acl::ndk::BionicConfig
    g_ndk_cfg;  // validated at boot; the linker bootstraps lazily from it
bool g_ndk_have_cfg = false;

// libcore.io.Linux.setenv and unsetenv, which android.system.Os.setenv and
// unsetenv reach, as libcore's do them: glibc's setenv or unsetenv, a
// NullPointerException for a null string and an ErrnoException when the call
// fails. Then the same change in bionic's environment, which the app's native
// code reads (acl::ndk::set_bionic_env): on Android both sides share one libc,
// and Qt's Java loader hands its native side the plugin paths this way.
void throw_errno(JNIEnv* env, const char* call, int err) {
  jclass c = env->FindClass("android/system/ErrnoException");
  if (c == nullptr)
    return;  // FindClass threw
  jmethodID ctor = env->GetMethodID(c, "<init>", "(Ljava/lang/String;I)V");
  jstring fn = ctor != nullptr ? env->NewStringUTF(call) : nullptr;
  if (fn != nullptr) {
    if (auto* e = static_cast<jthrowable>(env->NewObject(c, ctor, fn, err)))
      env->Throw(e);
  }
  env->DeleteLocalRef(c);
}

void throw_npe(JNIEnv* env) {
  if (jclass c = env->FindClass("java/lang/NullPointerException"))
    env->ThrowNew(c, nullptr);
}

void linux_setenv(JNIEnv* env,
                  jobject,
                  jstring name,
                  jstring value,
                  jboolean overwrite) {
  if (name == nullptr || value == nullptr) {
    throw_npe(env);
    return;
  }
  const char* n = env->GetStringUTFChars(name, nullptr);
  if (n == nullptr)
    return;  // OutOfMemoryError is pending
  const char* v = env->GetStringUTFChars(value, nullptr);
  if (v == nullptr) {
    env->ReleaseStringUTFChars(name, n);
    return;
  }
  if (::setenv(n, v, overwrite ? 1 : 0) == -1)
    throw_errno(env, "setenv", errno);
  else
    acl::ndk::set_bionic_env(n, v, overwrite == JNI_TRUE);
  env->ReleaseStringUTFChars(value, v);
  env->ReleaseStringUTFChars(name, n);
}

void linux_unsetenv(JNIEnv* env, jobject, jstring name) {
  if (name == nullptr) {
    throw_npe(env);
    return;
  }
  const char* n = env->GetStringUTFChars(name, nullptr);
  if (n == nullptr)
    return;
  if (::unsetenv(n) == -1)
    throw_errno(env, "unsetenv", errno);
  else
    acl::ndk::set_bionic_env(n, nullptr, true);
  env->ReleaseStringUTFChars(name, n);
}

void register_env_mirror(JNIEnv* env) {
  jclass linux = env->FindClass("libcore/io/Linux");
  if (linux == nullptr) {
    env->ExceptionClear();
    log::w(kTag, "libcore.io.Linux not found: Java's setenv stays glibc's");
    return;
  }
  const JNINativeMethod m[] = {
      {const_cast<char*>("setenv"),
       const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;Z)V"),
       reinterpret_cast<void*>(linux_setenv)},
      {const_cast<char*>("unsetenv"),
       const_cast<char*>("(Ljava/lang/String;)V"),
       reinterpret_cast<void*>(linux_unsetenv)},
  };
  if (env->RegisterNatives(linux, m, 2) == JNI_OK) {
    log::i(kTag, "Os.setenv/unsetenv -> glibc and bionic environments");
  } else {
    env->ExceptionClear();
    log::w(kTag, "libcore.io.Linux setenv/unsetenv not replaced");
  }
  env->DeleteLocalRef(linux);
}

// Bootstrap the bionic linker on FIRST use, not at ART boot. Bootstrapping has
// process-global side effects — it briefly maps bionic libc and touches signal
// state — and doing it eagerly during the native-floor setup, before
// load_system_resources, made the real libandroidfw fail to open
// framework-res.apk (every app then lost its resources). Deferring to the first
// actual bionic .so runs it after the framework is up, on the app thread that
// needs it. Returns g_ndk_rt or nullptr.
acl::ndk::BionicRuntime* ensure_ndk_rt() {
  if (g_ndk_rt != nullptr)
    return g_ndk_rt;
  if (!g_ndk_have_cfg)
    return nullptr;
  std::string why;
  acl::ndk::BionicRuntime* rt =
      acl::ndk::BionicRuntime::instance(g_ndk_cfg, &why);
  if (rt == nullptr) {
    log::w(kTag, "NDK bionic loader: bootstrap failed: {}", why);
    return nullptr;
  }
  g_ndk_rt = rt;
  log::i(kTag, "NDK bionic linker bootstrapped (first native lib)");
  return rt;
}

// a4l supplements a framework native lib the host build omits.
// android.media.ImageReader's <clinit> does loadLibrary("media_jni") then
// nativeClassInit(); there is no host libmedia_jni.so, so satisfy the load by
// registering a4l's natives and reporting success, which is what the real
// lib's JNI_OnLoad would do before <clinit> calls nativeClassInit. True when
// `path` was that library.
bool supplement_media_jni(JNIEnv* env, const std::string& path) {
#if ACL_HAVE_GL
  if (path.find("libmedia_jni.so") == std::string::npos)
    return false;
  // Every caller registers all three. ImageReader, MediaCodec and
  // MediaCodecList each load the library from their class initializer, on
  // whichever thread first touches them, and registering a class's natives
  // waits for that class to initialize: doing it once behind a lock has one
  // thread hold the lock and wait for a class whose initializer is waiting
  // for the lock. Registering again is harmless and takes well under a
  // millisecond, as long as nothing slow hides in it (see codecs() in
  // media_codec_list_jni.cpp).
  register_image_reader_natives(env);
  // MediaCodec sync decode -> Surface over CodecDecoder (M5)
  register_media_codec_natives(env);
  // MediaCodecList: advertise a4l's decoder (ExoPlayer gate)
  register_media_codec_list_natives(env);
  // MediaMetadataRetriever loads the library from its initializer too
  register_media_metadata_retriever_natives(env);
  log::i(kTag,
         "loadLibrary(media_jni): registered acl ImageReader + MediaCodec + "
         "MediaCodecList natives");
  return true;
#else
  (void)env;
  (void)path;
  return false;
#endif
}

// android.renderscript.RenderScript's <clinit> loads librs_jni, which a4l does
// not have: its natives are a4l's own (renderscript_jni.cpp), and the load is
// taken as done once they are registered. True when `path` was that library.
bool supplement_rs_jni(JNIEnv* env, const std::string& path) {
  const std::size_t slash = path.rfind('/');
  const std::string name =
      slash == std::string::npos ? path : path.substr(slash + 1);
  if (name != "librs_jni.so")
    return false;
  register_renderscript_natives(env);
  return true;
}

// android.media.audiofx's AudioEffect and Visualizer load libaudioeffect_jni
// from their class initializers, and a4l has no such library: the class fails
// to initialize, and with it a call app that asks for an echo canceller. The
// load is taken as done once a4l's natives are registered for `caller`. True
// when `path` was that library.
bool supplement_audio_effect_jni(JNIEnv* env,
                                 const std::string& path,
                                 jclass caller) {
  if (path.substr(path.rfind('/') + 1) != "libaudioeffect_jni.so")
    return false;
  register_audio_effect_natives(env, caller);
  return true;
}

#if ACL_HAVE_GL
// Runtime.nativeLoad where there is no bionic loader (ACL_BIONIC_LINKER
// unset, as on arm64): media_jni is supplemented as above and every other
// library goes to ART's own loader, unchanged.
using JvmNativeLoadFn = jstring (*)(JNIEnv*, jstring, jobject, jclass);
JvmNativeLoadFn g_art_native_load = nullptr;

jstring JNICALL supplement_native_load(JNIEnv* env,
                                       jclass,
                                       jstring jpath,
                                       jobject loader,
                                       jclass caller) {
  const char* c = jpath ? env->GetStringUTFChars(jpath, nullptr) : nullptr;
  const std::string path = c ? c : "";
  if (c)
    env->ReleaseStringUTFChars(jpath, c);
  if (supplement_media_jni(env, path) || supplement_rs_jni(env, path) ||
      supplement_audio_effect_jni(env, path, caller))
    return nullptr;
  return g_art_native_load(env, jpath, loader, caller);
}
#endif  // ACL_HAVE_GL

// Whether `loader` is that of another app's package (PackageContext). By its
// name: FindClass here sees the boot classes alone, and that one is the app's.
bool is_package_loader(JNIEnv* env, jobject loader) {
  if (loader == nullptr)
    return false;
  jclass k = env->GetObjectClass(loader);
  jclass class_class = env->GetObjectClass(k);
  jmethodID get_name =
      env->GetMethodID(class_class, "getName", "()Ljava/lang/String;");
  auto name = get_name != nullptr
                  ? static_cast<jstring>(env->CallObjectMethod(k, get_name))
                  : nullptr;
  bool is = false;
  if (name != nullptr) {
    if (const char* c = env->GetStringUTFChars(name, nullptr)) {
      is = std::strcmp(c, "org.acl.internal.PackageContext$Loader") == 0;
      env->ReleaseStringUTFChars(name, c);
    }
    env->DeleteLocalRef(name);
  }
  if (env->ExceptionCheck())
    env->ExceptionClear();
  env->DeleteLocalRef(class_class);
  env->DeleteLocalRef(k);
  return is;
}

// Puts back the class loader FindClass falls back to, once another package's
// library is loaded: the app's own libraries look for the app's classes.
class RestoreLoader {
 public:
  RestoreLoader(acl::ndk::BionicRuntime* rt, JNIEnv* env, jobject loader)
      : rt_(is_package_loader(env, loader) ? rt : nullptr),
        env_(env),
        was_(rt_ != nullptr ? rt->app_class_loader(env) : nullptr) {}
  ~RestoreLoader() {
    if (rt_ == nullptr)
      return;
    rt_->set_app_class_loader(env_, was_);
    if (was_ != nullptr)
      env_->DeleteLocalRef(was_);
  }
  RestoreLoader(const RestoreLoader&) = delete;
  RestoreLoader& operator=(const RestoreLoader&) = delete;

 private:
  acl::ndk::BionicRuntime* rt_;
  JNIEnv* env_;
  jobject was_;
};

// The app's native libraries, each loaded once per class loader, as ART's
// LoadNativeLibrary has it. JNI_OnLoad ran on every System.loadLibrary call,
// and Discord's ends the app when it runs twice: it makes a class whose static
// initializer loads the same library again.
class LoadedLibs {
 public:
  enum class Begin {
    Load,     // the caller loads it, and calls end()
    Loaded,   // it is loaded
    Loading,  // this thread is loading it, further up its stack
  };
  // Waits while another thread is loading it. `handle` and `by_class` are what
  // end() was given, for Loaded.
  Begin begin(JNIEnv* env,
              const std::string& path,
              jobject loader,
              void** handle,
              bool* by_class) {
    std::unique_lock<std::mutex> lock(mu_);
    for (;;) {
      Lib* lib = find(env, path, loader);
      if (lib == nullptr) {
        libs_[path].push_back(
            {loader != nullptr ? env->NewWeakGlobalRef(loader) : nullptr,
             nullptr, false, std::this_thread::get_id()});
        return Begin::Load;
      }
      if (lib->handle != nullptr) {
        *handle = lib->handle;
        *by_class = lib->by_class;
        return Begin::Loaded;
      }
      if (lib->by == std::this_thread::get_id())
        return Begin::Loading;
      done_.wait(lock);
    }
  }
  // The load is over. No handle: it failed, and the next call tries again.
  void end(JNIEnv* env,
           const std::string& path,
           jobject loader,
           void* handle,
           bool by_class) {
    {
      const std::lock_guard<std::mutex> lock(mu_);
      if (Lib* lib = find(env, path, loader)) {
        lib->handle = handle;
        lib->by_class = by_class;
        if (handle == nullptr) {
          if (lib->loader != nullptr)
            env->DeleteWeakGlobalRef(lib->loader);
          std::vector<Lib>& of = libs_[path];
          of.erase(of.begin() + (lib - of.data()));
        }
      }
    }
    done_.notify_all();
  }

 private:
  struct Lib {
    jweak loader;        // null: the boot loader
    void* handle;        // null while it is loading
    bool by_class;       // its natives are bound a class at a time
    std::thread::id by;  // who is loading it
  };
  Lib* find(JNIEnv* env, const std::string& path, jobject loader) {
    const auto it = libs_.find(path);
    if (it == libs_.end())
      return nullptr;
    for (Lib& lib : it->second) {
      if ((lib.loader == nullptr) == (loader == nullptr) &&
          (loader == nullptr || env->IsSameObject(lib.loader, loader)))
        return &lib;
    }
    return nullptr;
  }
  std::mutex mu_;
  std::condition_variable done_;
  std::map<std::string, std::vector<Lib>> libs_;  // guarded by mu_
};

LoadedLibs& loaded_libs() {
  static LoadedLibs* const libs = new LoadedLibs;  // outlives every thread
  return *libs;
}

// Override of java.lang.Runtime.nativeLoad(String absPath, ClassLoader, Class
// caller): returns null on success, an error String otherwise (the libcore
// contract). `caller` is the class whose System.loadLibrary triggered the load
// (libcore Runtime.loadLibrary0's fromClass); it is null on the 2-arg
// nativeLoad(filename, loader) overload.
jstring JNICALL ndk_native_load(JNIEnv* env,
                                jclass,
                                jstring jpath,
                                jobject loader,
                                jobject caller) {
  const char* c = jpath ? env->GetStringUTFChars(jpath, nullptr) : nullptr;
  const std::string path = c ? c : "";
  if (c)
    env->ReleaseStringUTFChars(jpath, c);
  // Logged here too: an app often catches the UnsatisfiedLinkError and goes on
  // without the library, or with another name, and the reason is lost.
  auto err = [&](const std::string& m) {
    log::w(kTag, "native lib {} not loaded: {}", path, m);
    return env->NewStringUTF(m.c_str());
  };
  if (path.empty())
    return err("acl: empty library path");

  if (acl::ndk::is_bionic_elf(path.c_str())) {
    acl::ndk::BionicRuntime* rt =
        ensure_ndk_rt();  // lazy bootstrap (see ensure_ndk_rt)
    if (rt == nullptr)
      return err("acl-bionic: loader unavailable (bootstrap failed)");
    // Give the wrapped FindClass the app's class loader so the lib's JNI_OnLoad
    // can resolve app classes (e.g. io/flutter/embedding/engine/FlutterJNI)
    // that live in the app loader, not the boot loader FindClass otherwise
    // searches. ART's own LoadNativeLibrary does this via a class-loader
    // override; here `loader` is Runtime.nativeLoad's ClassLoader arg.
    void* h = nullptr;
    bool by_class = false;
    std::string why;
    const auto begun = loaded_libs().begin(env, path, loader, &h, &by_class);
    if (begun == LoadedLibs::Begin::Loaded) {
      if (by_class) {
        if (jclass k = acl::ndk::loading_class(env, caller, loader)) {
          acl::ndk::bind_class_natives(*rt, h, env, k);
          env->DeleteLocalRef(k);
        }
        if (env->ExceptionCheck())
          env->ExceptionClear();
      }
      return nullptr;
    }
    const RestoreLoader restore(rt, env, loader);
    rt->set_app_class_loader(env, loader);
    if (begun == LoadedLibs::Begin::Loading) {
      // From inside its JNI_OnLoad. The natives are not bound yet, and the
      // class that asks may call one as soon as this returns.
      if (void* again = rt->load(path.c_str(), &why)) {
        if (acl::ndk::bind_lib_natives(*rt, again, env, loader, path.c_str()) ==
            0) {
          if (jclass k = acl::ndk::loading_class(env, caller, loader)) {
            acl::ndk::bind_class_natives(*rt, again, env, k);
            env->DeleteLocalRef(k);
          }
        }
      }
      if (env->ExceptionCheck())
        env->ExceptionClear();
      return nullptr;
    }
#if ACL_HAVE_GL
    if (path.ends_with("/libflutter.so")) {
      const char* mode = std::getenv("ACL_SURFACEVIEW");
      std::lock_guard<std::mutex> lk(g_gl_session.mtx);
      if (!g_gl_session.ready &&
          !(mode != nullptr && std::strcmp(mode, "gl") == 0))
        g_gl_session.views_with_engine = g_gl_session.no_gl_session = true;
    }
#endif
    {
      const acl::ndk::BionicRuntime::LoadingFor loading(loader);
      h = rt->load_library(path.c_str(), g_ndk_vm, env, &why);
    }
    if (h == nullptr) {
      loaded_libs().end(env, path, loader, nullptr, false);
      return err("acl-bionic: " + why);
    }
    log::i(kTag, "loaded bionic native lib {}", path);
    // JNI_OnLoad's RegisterNatives (driven by load_library) binds what the lib
    // chose to register. Natives ART would otherwise bind by dlsym'ing
    // Java_pkg_Class_method can't resolve at all — the lib lives in the bionic
    // linker's namespace, so ART has no handle for it — so bind them here,
    // eagerly. bind_lib_natives walks the .so's exported Java_* symbols and
    // binds EVERY class it provides natives for (libGDX-style: one .so, natives
    // across Gdx2DPixmap/BufferUtils/…), not just the loading class. See
    // ndk/native_bind.h.
    int bound = acl::ndk::bind_lib_natives(*rt, h, env, loader, path.c_str());
    by_class = bound == 0;
    if (by_class) {
      // A boot-classpath lib (null loader) or a .so with no by-name exports —
      // fall back to binding just the class that asked for the library.
      if (jclass k = acl::ndk::loading_class(env, caller, loader)) {
        bound = acl::ndk::bind_class_natives(*rt, h, env, k);
        env->DeleteLocalRef(k);
      }
    }
    loaded_libs().end(env, path, loader, h, by_class);
    if (bound > 0)
      log::i(kTag, "bound {} native(s) by name across the lib's classes",
             bound);
#if ACL_HAVE_GL
    // A GLSurfaceView's context may already be current on this thread, bound
    // before this library brought native GL with it.
    acl::gfx::egl_app_route_current_to_native_gl();
#endif
    // The present loop watches the main thread's NDK ALooper; tell it there is
    // one now, in case this is the app's first native library and the loop is
    // already running.
    // Not FindClass: it looks in the loader of whoever loads the library.
    if (g_present_driver_cls != nullptr) {
      if (jmethodID m = env->GetStaticMethodID(g_present_driver_cls,
                                               "onNativeLibraryLoaded", "()V"))
        env->CallStaticVoidMethod(g_present_driver_cls, m);
    }
    if (env->ExceptionCheck())
      env->ExceptionClear();
    return nullptr;
  }
  if (path.find("!/") != std::string::npos)
    return err("not a stored, page-aligned bionic library in the archive");
  if (supplement_media_jni(env, path) || supplement_rs_jni(env, path) ||
      supplement_audio_effect_jni(env, path, static_cast<jclass>(caller)))
    return nullptr;
  // Not a bionic app lib: a glibc/system lib (a4l's own soundpool, or an ART
  // system lib like conscrypt's libjavacrypto that a boot class loads). ART
  // resolves a bare library NAME within its own namespaces' search paths; our
  // override replaced that, so a plain dlopen of the bare name fails ("cannot
  // open shared object file"), which silently broke conscrypt — and thus APK
  // signature verification and framework-res — for every real app. Replicate
  // the one search we need: if the bare name isn't on the glibc path, look in
  // ART's own lib dir ($ACL_ART_HOME/lib64), where those system libs live
  // (their $ORIGIN-relative NEEDED then resolve from the same dir).
  void* h = ::dlopen(path.c_str(), RTLD_NOW | RTLD_GLOBAL);
  if (h == nullptr && path.find('/') == std::string::npos) {
    if (const char* home = std::getenv("ACL_ART_HOME");
        home != nullptr && *home != '\0') {
      const std::string full = std::string(home) + "/lib64/" + path;
      h = ::dlopen(full.c_str(), RTLD_NOW | RTLD_GLOBAL);
    }
  }
  if (h == nullptr) {
    const char* e = ::dlerror();
    return err(e ? e : "dlopen failed");
  }
  if (void* onload = ::dlsym(h, "JNI_OnLoad"))
    reinterpret_cast<jint (*)(JavaVM*, void*)>(onload)(g_ndk_vm, nullptr);
  return nullptr;
}
#endif  // ACL_HAVE_JNI

// ── JVMTI diagnostic (ACL_JVMTI_DIAG)
// ───────────────────────────────────────────────────────── ART strips the
// class name/stack from boot-classloader NoClassDefFoundErrors, so an
// app-swallowed one is opaque. This JVMTI Exception hook names the exact
// throwing Java method + bytecode location (the site that referenced the
// missing class), which -verbose:class cannot. Opt-in; needs the
// -Xplugin:libopenjdkjvmti[d].so option (added below when the env is set).
void JNICALL acl_jvmti_exception(jvmtiEnv* jvmti,
                                 JNIEnv* jni,
                                 jthread thread,
                                 jmethodID method,
                                 jlocation location,
                                 jobject exception,
                                 jmethodID,
                                 jlocation) {
  if (exception == nullptr)
    return;
  jclass exc_cls = jni->GetObjectClass(exception);
  char* exc_sig = nullptr;
  if (jvmti->GetClassSignature(exc_cls, &exc_sig, nullptr) !=
          JVMTI_ERROR_NONE ||
      exc_sig == nullptr) {
    jni->DeleteLocalRef(exc_cls);
    return;
  }
  // The throwing method's declaring class — logged, and also used to surface
  // exceptions thrown from the window-add path (ViewRootImpl.setView's original
  // RuntimeException is masked when WindowManagerGlobal.addView's catch rolls
  // back and the rollback itself throws).
  char *mname = nullptr, *dsig = nullptr;
  jclass decl = nullptr;
  jvmti->GetMethodName(method, &mname, nullptr, nullptr);
  if (jvmti->GetMethodDeclaringClass(method, &decl) == JVMTI_ERROR_NONE &&
      decl != nullptr)
    jvmti->GetClassSignature(decl, &dsig, nullptr);
  // Log the opaque class-loader errors AND anything thrown from the window-add
  // machinery (so the masked original setView failure is named at throw time,
  // before the rollback discards it). ACL_JVMTI_ALL=1 widens the net to every
  // throw except the noisy benign ClassNotFoundException (LayoutInflater prefix
  // probing) — used to catch a RuntimeException masked by a later rollback.
  const bool log_all = [] {
    const char* v = std::getenv("ACL_JVMTI_ALL");
    return v != nullptr && *v != '\0';
  }();
  const bool interesting =
      std::strstr(exc_sig, "NoClassDefFoundError") != nullptr ||
      std::strstr(exc_sig, "ExceptionInInitializerError") != nullptr ||
      (!log_all && std::strstr(exc_sig, "ClassNotFoundException") != nullptr) ||
      (log_all && std::strstr(exc_sig, "ClassNotFoundException") == nullptr) ||
      (dsig != nullptr &&
       (std::strstr(dsig, "ViewRootImpl") != nullptr ||
        std::strstr(dsig, "WindowManagerGlobal") != nullptr));
  if (interesting) {
    // Throwable.detailMessage names the class for ClassNotFoundException (and
    // holds the stripped text for the boot NoClassDefFoundError). Read the
    // field directly — GetObjectField is safe with an exception pending (it
    // invokes no Java), unlike CallObjectMethod(getMessage).
    std::string msg;
    if (jclass thr = jni->FindClass("java/lang/Throwable")) {
      if (jfieldID dm =
              jni->GetFieldID(thr, "detailMessage", "Ljava/lang/String;")) {
        if (auto s = static_cast<jstring>(jni->GetObjectField(exception, dm))) {
          if (const char* c = jni->GetStringUTFChars(s, nullptr)) {
            msg = c;
            jni->ReleaseStringUTFChars(s, c);
          }
          jni->DeleteLocalRef(s);
        }
      }
      jni->DeleteLocalRef(thr);
    }
    log::w(kTag, "JVMTI: {} msg='{}' at {}.{} loc={}", exc_sig, msg,
           dsig ? dsig : "?", mname ? mname : "?",
           static_cast<long long>(location));
  }
  // ACL_JVMTI_STACK=<text>: the thrower's Java stack for every exception whose
  // class signature contains <text>. Names who threw an exception the app
  // catches, or hands to a handler that prints nothing.
  static const char* const stack_of = std::getenv("ACL_JVMTI_STACK");
  if (stack_of != nullptr && *stack_of != '\0' &&
      std::strstr(exc_sig, stack_of) != nullptr) {
    constexpr jint kMax = 48;
    jvmtiFrameInfo frames[kMax];
    jint depth = 0;
    if (jvmti->GetStackTrace(thread, 0, kMax, frames, &depth) ==
        JVMTI_ERROR_NONE) {
      log::i(kTag, "JVMTI-STACK: {} ({} frames):", exc_sig, depth);
      for (jint f = 0; f < depth; ++f) {
        char* fn = nullptr;
        char* fd = nullptr;
        jclass fc = nullptr;
        jvmti->GetMethodName(frames[f].method, &fn, nullptr, nullptr);
        if (jvmti->GetMethodDeclaringClass(frames[f].method, &fc) ==
                JVMTI_ERROR_NONE &&
            fc != nullptr)
          jvmti->GetClassSignature(fc, &fd, nullptr);
        log::i(kTag, "JVMTI-STACK:   #{} {}{} @{}", f, fd ? fd : "?",
               fn ? fn : "?", static_cast<long long>(frames[f].location));
        if (fn)
          jvmti->Deallocate(reinterpret_cast<unsigned char*>(fn));
        if (fd)
          jvmti->Deallocate(reinterpret_cast<unsigned char*>(fd));
        if (fc)
          jni->DeleteLocalRef(fc);
      }
    }
  }
  if (mname)
    jvmti->Deallocate(reinterpret_cast<unsigned char*>(mname));
  if (dsig)
    jvmti->Deallocate(reinterpret_cast<unsigned char*>(dsig));
  if (decl)
    jni->DeleteLocalRef(decl);
  jvmti->Deallocate(reinterpret_cast<unsigned char*>(exc_sig));
  jni->DeleteLocalRef(exc_cls);
}

// ACL_JVMTI_TRACE: breakpoint-log key Flutter-embedding startup methods to see
// how far the engine gets (does executeDartEntrypoint run?). Breakpoints only
// fire for the named methods, so this is cheap (unlike global MethodEntry). Set
// from a ClassPrepare hook as the classes load.
// The first arguments of the method the thread has just entered, where they are
// strings or integers: what tells one call of a traced method from the next (a
// channel's name, a reply's number). Other arguments are named by kind. ART
// numbers a method's slots as dex does its registers, with the arguments last:
// the first is at max locals less the arguments' size, and is `this` unless
// the method is static.
std::string jvmti_entry_arguments(jvmtiEnv* jvmti,
                                  JNIEnv* jni,
                                  jthread thread,
                                  jmethodID method) {
  char* sig = nullptr;
  jint modifiers = 0;
  if (jvmti->GetMethodName(method, nullptr, &sig, nullptr) !=
          JVMTI_ERROR_NONE ||
      sig == nullptr)
    return {};
  jvmti->GetMethodModifiers(method, &modifiers);
  constexpr jint kStatic = 0x0008;
  constexpr int kMaxShown = 4;
  constexpr std::size_t kMaxText = 96;
  jint max_locals = 0;
  jint arguments_size = 0;
  if (jvmti->GetMaxLocals(method, &max_locals) != JVMTI_ERROR_NONE ||
      jvmti->GetArgumentsSize(method, &arguments_size) != JVMTI_ERROR_NONE ||
      arguments_size > max_locals) {
    jvmti->Deallocate(reinterpret_cast<unsigned char*>(sig));
    return {};
  }
  jint slot =
      max_locals - arguments_size + ((modifiers & kStatic) != 0 ? 0 : 1);
  std::string out;
  int shown = 0;
  for (const char* p = sig + 1; *p != '\0' && *p != ')' && shown < kMaxShown;
       ++shown) {
    std::string value = "?";
    switch (*p) {
      case 'I':
      case 'Z':
      case 'B':
      case 'S':
      case 'C': {
        jint v = 0;
        if (jvmti->GetLocalInt(thread, 0, slot, &v) == JVMTI_ERROR_NONE)
          value = std::to_string(v);
        slot += 1;
        ++p;
        break;
      }
      case 'J': {
        jlong v = 0;
        if (jvmti->GetLocalLong(thread, 0, slot, &v) == JVMTI_ERROR_NONE)
          value = std::to_string(v);
        slot += 2;
        ++p;
        break;
      }
      case 'F':
        value = "float";
        slot += 1;
        ++p;
        break;
      case 'D':
        value = "double";
        slot += 2;
        ++p;
        break;
      case 'L': {
        const char* end = std::strchr(p, ';');
        if (std::strncmp(p, "Ljava/lang/String;", 18) == 0) {
          jobject o = nullptr;
          if (jvmti->GetLocalObject(thread, 0, slot, &o) == JVMTI_ERROR_NONE) {
            if (o == nullptr) {
              value = "null";
            } else {
              const auto text = static_cast<jstring>(o);
              if (const char* c = jni->GetStringUTFChars(text, nullptr)) {
                value = '"' + std::string(c).substr(0, kMaxText) + '"';
                jni->ReleaseStringUTFChars(text, c);
              }
              jni->DeleteLocalRef(o);
            }
          }
        } else {
          value = "object";
        }
        slot += 1;
        p = end != nullptr ? end + 1 : p + std::strlen(p);
        break;
      }
      case '[': {
        while (*p == '[')
          ++p;
        if (*p == 'L') {
          const char* end = std::strchr(p, ';');
          p = end != nullptr ? end + 1 : p + std::strlen(p);
        } else if (*p != '\0') {
          ++p;
        }
        value = "array";
        slot += 1;
        break;
      }
      default:
        ++p;  // not a type: skip it and go on
        break;
    }
    if (!out.empty())
      out += ", ";
    out += value;
  }
  jvmti->Deallocate(reinterpret_cast<unsigned char*>(sig));
  return out;
}

void JNICALL acl_jvmti_breakpoint(jvmtiEnv* jvmti,
                                  JNIEnv* jni,
                                  jthread thread,
                                  jmethodID method,
                                  jlocation) {
  char* mname = nullptr;
  char* dsig = nullptr;
  jclass decl = nullptr;
  jvmti->GetMethodName(method, &mname, nullptr, nullptr);
  if (jvmti->GetMethodDeclaringClass(method, &decl) == JVMTI_ERROR_NONE &&
      decl != nullptr)
    jvmti->GetClassSignature(decl, &dsig, nullptr);
  log::i(kTag, "JVMTI-TRACE: entered {}.{}({})", dsig ? dsig : "?",
         mname ? mname : "?",
         jvmti_entry_arguments(jvmti, jni, thread, method));
  // For Runtime.exit/halt (ACL_TRACE_EXIT), dump WHO is exiting — a clean
  // System.exit(0) during startup is otherwise anonymous (ART logs the status,
  // not the caller).
  const bool is_exit = mname != nullptr && (std::strcmp(mname, "exit") == 0 ||
                                            std::strcmp(mname, "halt") == 0);
  if (is_exit) {
    constexpr jint kMax = 32;
    jvmtiFrameInfo frames[kMax];
    jint depth = 0;
    bool from_uncaught = false;
    if (jvmti->GetStackTrace(thread, 0, kMax, frames, &depth) ==
        JVMTI_ERROR_NONE) {
      log::i(kTag, "JVMTI-TRACE: exit caller stack ({} frames):", depth);
      for (jint f = 0; f < depth; ++f) {
        char* fn = nullptr;
        char* fd = nullptr;
        jclass fc = nullptr;
        jvmti->GetMethodName(frames[f].method, &fn, nullptr, nullptr);
        if (jvmti->GetMethodDeclaringClass(frames[f].method, &fc) ==
                JVMTI_ERROR_NONE &&
            fc != nullptr)
          jvmti->GetClassSignature(fc, &fd, nullptr);
        // An exit dispatched from an uncaught-exception handler is a
        // crash-handler self-kill: many apps (Pandora's
        // StatsUncaughtExceptionHandler) install a default handler that
        // System.exit(0)s on ANY uncaught background exception, so one
        // analytics-SDK exception in a worker takes the whole process down
        // before the UI. That is the pattern ACL_SUPPRESS_EXIT neutralizes --
        // NOT a deliberate quit (a Quit button's exit has no uncaughtException
        // frame).
        if (fn != nullptr && std::strcmp(fn, "uncaughtException") == 0)
          from_uncaught = true;
        log::i(kTag, "JVMTI-TRACE:   #{} {}{}", f, fd ? fd : "?",
               fn ? fn : "?");
        if (fn)
          jvmti->Deallocate(reinterpret_cast<unsigned char*>(fn));
        if (fd)
          jvmti->Deallocate(reinterpret_cast<unsigned char*>(fd));
      }
    }
    // ACL_SUPPRESS_EXIT: abort a crash-handler self-kill by forcing
    // Runtime.exit/halt to return early (the process keeps running; the
    // offending worker thread just dies with its exception logged). Opt-in and
    // scoped to uncaught-handler exits so ordinary System.exit() still works.
    static const bool suppress = [] {
      const char* v = std::getenv("ACL_SUPPRESS_EXIT");
      return v != nullptr && *v != '\0' && *v != '0';
    }();
    if (suppress && from_uncaught) {
      if (jvmti->ForceEarlyReturnVoid(thread) == JVMTI_ERROR_NONE)
        log::w(kTag,
               "JVMTI: suppressed crash-handler System.exit "
               "(ACL_SUPPRESS_EXIT); process continues");
      else
        log::w(kTag,
               "JVMTI: ForceEarlyReturnVoid failed — exit not suppressed");
    }
  }
  if (mname)
    jvmti->Deallocate(reinterpret_cast<unsigned char*>(mname));
  if (dsig)
    jvmti->Deallocate(reinterpret_cast<unsigned char*>(dsig));
}
void JNICALL acl_jvmti_class_prepare(jvmtiEnv* jvmti,
                                     JNIEnv*,
                                     jthread,
                                     jclass klass) {
  char* sig = nullptr;
  if (jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE ||
      sig == nullptr)
    return;
  // ACL_JVMTI_TRACE=<list>: "Lpkg/Class;.method" entries separated by commas
  // name the methods to break on ("*" for every method of the class). Any
  // other value keeps the Flutter-embedding set below.
  static const std::vector<std::pair<std::string, std::string>> wanted = [] {
    std::vector<std::pair<std::string, std::string>> out;
    const char* v = std::getenv("ACL_JVMTI_TRACE");
    std::string list = v != nullptr ? v : "";
    std::size_t pos = 0;
    while (pos < list.size()) {
      std::size_t end = list.find(',', pos);
      if (end == std::string::npos)
        end = list.size();
      const std::string item = list.substr(pos, end - pos);
      const std::size_t dot = item.find(";.");
      if (dot != std::string::npos)
        out.emplace_back(item.substr(0, dot + 1), item.substr(dot + 2));
      pos = end + 1;
    }
    return out;
  }();
  if (!wanted.empty()) {
    jint n = 0;
    jmethodID* ms = nullptr;
    bool any = false;
    for (const auto& w : wanted)
      any = any || w.first == sig;
    if (any && jvmti->GetClassMethods(klass, &n, &ms) == JVMTI_ERROR_NONE) {
      for (jint i = 0; i < n; ++i) {
        char* mn = nullptr;
        if (jvmti->GetMethodName(ms[i], &mn, nullptr, nullptr) !=
                JVMTI_ERROR_NONE ||
            mn == nullptr)
          continue;
        for (const auto& w : wanted) {
          if (w.first == sig && (w.second == "*" || w.second == mn)) {
            if (jvmti->SetBreakpoint(ms[i], 0) == JVMTI_ERROR_NONE)
              log::i(kTag, "JVMTI-TRACE:   bp on {}.{}", sig, mn);
            break;
          }
        }
        jvmti->Deallocate(reinterpret_cast<unsigned char*>(mn));
      }
      jvmti->Deallocate(reinterpret_cast<unsigned char*>(ms));
    }
    jvmti->Deallocate(reinterpret_cast<unsigned char*>(sig));
    return;
  }
  const bool interesting = std::strstr(sig, "engine/FlutterJNI") != nullptr;
  if (interesting) {
    int set = 0;
    jint n = 0;
    jmethodID* ms = nullptr;
    if (jvmti->GetClassMethods(klass, &n, &ms) == JVMTI_ERROR_NONE) {
      for (jint i = 0; i < n; ++i) {
        char* mn = nullptr;
        if (jvmti->GetMethodName(ms[i], &mn, nullptr, nullptr) ==
                JVMTI_ERROR_NONE &&
            mn != nullptr) {
          if (std::strstr(mn, "runBundle") ||
              std::strstr(mn, "PlatformMessage") ||
              std::strstr(mn, "ViewportMetrics") || std::strstr(mn, "spawn") ||
              std::strstr(mn, "onFirstFrame") || std::strstr(mn, "Vsync"))
            if (jvmti->SetBreakpoint(ms[i], 0) == JVMTI_ERROR_NONE) {
              ++set;
              log::i(kTag, "JVMTI-TRACE:   bp on {}", mn);
            }
          jvmti->Deallocate(reinterpret_cast<unsigned char*>(mn));
        }
      }
      jvmti->Deallocate(reinterpret_cast<unsigned char*>(ms));
    }
    log::i(kTag, "JVMTI-TRACE: prepared {} ({} breakpoints)", sig, set);
  }
  jvmti->Deallocate(reinterpret_cast<unsigned char*>(sig));
}

// ── Java-stack sampler (ACL_STALL_DIAG=<seconds>)
// ───────────────────────────────────────────── When an app renders nothing,
// the question is always "what is the UI thread actually doing?". eu-stack
// cannot answer it: a4l runs ART interpreted, so every native stack is an
// unreadable tower of art::interpreter::ExecuteSwitchImplCpp frames with no
// Java identity. SIGQUIT cannot either — a4l embeds ART with JNI_CreateJavaVM,
// so ART's SignalCatcher/thread-dump is never wired up. This samples the "main"
// thread's JAVA stack from a watchdog thread every N seconds and logs it, which
// names the method the UI thread is spending its time in.
void jvmti_stack_sampler(JavaVM* vm, jvmtiEnv* jvmti, int period_s) {
  JNIEnv* env = nullptr;
  JavaVMAttachArgs args{JNI_VERSION_1_6, const_cast<char*>("acl-stall-diag"),
                        nullptr};
  if (vm->AttachCurrentThreadAsDaemon(reinterpret_cast<void**>(&env), &args) !=
      JNI_OK)
    return;
  // Deep enough to reach the bottom of a real UI stack: a React Native draw
  // nests one ReactViewGroup per JS view, so 24 frames did not even leave the
  // view tree.
  constexpr jint kMaxFrames = 160;
  for (;;) {
    std::this_thread::sleep_for(std::chrono::seconds(period_s));
    jint count = 0;
    jthread* threads = nullptr;
    if (jvmti->GetAllThreads(&count, &threads) != JVMTI_ERROR_NONE ||
        threads == nullptr)
      continue;
    for (jint i = 0; i < count; ++i) {
      jvmtiThreadInfo info{};
      if (jvmti->GetThreadInfo(threads[i], &info) != JVMTI_ERROR_NONE)
        continue;
      const bool is_main =
          info.name != nullptr && std::strcmp(info.name, "main") == 0;
      if (info.name != nullptr)
        jvmti->Deallocate(reinterpret_cast<unsigned char*>(info.name));
      if (!is_main)
        continue;
      jvmtiFrameInfo frames[kMaxFrames];
      jint depth = 0;
      if (jvmti->GetStackTrace(threads[i], 0, kMaxFrames, frames, &depth) !=
          JVMTI_ERROR_NONE)
        break;
      log::i(kTag, "stall-diag: main thread Java stack ({} frames)", depth);
      for (jint f = 0; f < depth; ++f) {
        char *mname = nullptr, *dsig = nullptr;
        jclass decl = nullptr;
        jvmti->GetMethodName(frames[f].method, &mname, nullptr, nullptr);
        if (jvmti->GetMethodDeclaringClass(frames[f].method, &decl) ==
                JVMTI_ERROR_NONE &&
            decl != nullptr)
          jvmti->GetClassSignature(decl, &dsig, nullptr);
        log::i(kTag, "stall-diag:   #{} {}{}", f, dsig != nullptr ? dsig : "?",
               mname != nullptr ? mname : "?");
        if (mname != nullptr)
          jvmti->Deallocate(reinterpret_cast<unsigned char*>(mname));
        if (dsig != nullptr)
          jvmti->Deallocate(reinterpret_cast<unsigned char*>(dsig));
        if (decl != nullptr)
          env->DeleteLocalRef(decl);
      }
      break;
    }
    for (jint i = 0; i < count; ++i)
      env->DeleteLocalRef(threads[i]);
    jvmti->Deallocate(reinterpret_cast<unsigned char*>(threads));
  }
}

// Attach a JVMTI env to the running VM and enable the Exception event.
// Best-effort; needs the JVMTI plugin loaded (-Xplugin) — GetEnv(JVMTI_VERSION)
// returns JNI_EVERSION otherwise.
void install_jvmti_diag(JavaVM* vm) {
  jvmtiEnv* jvmti = nullptr;
  if (vm->GetEnv(reinterpret_cast<void**>(&jvmti), JVMTI_VERSION_1_2) !=
          JNI_OK ||
      jvmti == nullptr) {
    log::w(kTag,
           "JVMTI: plugin not loaded (GetEnv failed) — no exception naming");
    return;
  }
  const bool trace = [] {
    const char* v = std::getenv("ACL_JVMTI_TRACE");
    return v != nullptr && *v != '\0';
  }();
  // ACL_TRACE_EXIT: break on Runtime.exit/halt and dump the caller's Java
  // stack, to name whoever cleanly System.exit()s during startup (ART logs the
  // status, not the caller). ACL_SUPPRESS_EXIT: additionally abort
  // crash-handler self-kills (exit from an uncaught-exception handler) via
  // ForceEarlyReturnVoid, so one background analytics-SDK exception can't take
  // the whole process down before the UI. Both use the same Runtime.exit/halt
  // breakpoints.
  const bool trace_exit = [] {
    for (const char* v :
         {std::getenv("ACL_TRACE_EXIT"), std::getenv("ACL_SUPPRESS_EXIT")})
      if (v != nullptr && *v != '\0' && *v != '0')
        return true;
    return false;
  }();
  const bool suppress_exit = [] {
    const char* v = std::getenv("ACL_SUPPRESS_EXIT");
    return v != nullptr && *v != '\0' && *v != '0';
  }();
  jvmtiCapabilities caps{};
  caps.can_generate_exception_events = 1;
  if (trace || trace_exit) {
    caps.can_generate_breakpoint_events = 1;
  }
  if (trace) {
    caps.can_access_local_variables = 1;  // a traced method's arguments
  }
  if (suppress_exit) {
    caps.can_force_early_return = 1;
  }
  jvmti->AddCapabilities(&caps);
  jvmtiEventCallbacks cbs{};
  cbs.Exception = &acl_jvmti_exception;
  if (trace) {
    cbs.ClassPrepare = &acl_jvmti_class_prepare;
  }
  if (trace || trace_exit) {
    cbs.Breakpoint = &acl_jvmti_breakpoint;
  }
  jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
  jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_EXCEPTION, nullptr);
  if (trace) {
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE,
                                    nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_BREAKPOINT,
                                    nullptr);
    log::i(kTag, "JVMTI: Flutter startup tracing enabled (ACL_JVMTI_TRACE)");
  }
  if (trace_exit) {
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_BREAKPOINT,
                                    nullptr);
    // java.lang.Runtime is already loaded (VM init), so class_prepare won't
    // fire for it — set the breakpoints directly. System.exit -> Runtime.exit
    // -> Runtime.halt.
    jvmtiEnv* je = jvmti;
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK &&
        env != nullptr) {
      if (jclass rt = env->FindClass("java/lang/Runtime")) {
        int set = 0;
        for (const char* m : {"exit", "halt"}) {
          if (jmethodID mid = env->GetMethodID(rt, m, "(I)V")) {
            if (je->SetBreakpoint(mid, 0) == JVMTI_ERROR_NONE)
              ++set;
          }
          env->ExceptionClear();
        }
        log::i(kTag,
               "JVMTI: exit {} enabled ({} breakpoints on Runtime.exit/halt)",
               suppress_exit ? "suppression" : "tracing", set);
        env->DeleteLocalRef(rt);
      }
    }
  }
  log::i(kTag, "JVMTI: exception naming enabled (ACL_JVMTI_DIAG)");
  if (const char* s = std::getenv("ACL_STALL_DIAG");
      s != nullptr && *s != '\0') {
    const int period = std::max(1, std::atoi(s));
    std::thread(jvmti_stack_sampler, vm, jvmti, period).detach();
    log::i(kTag,
           "JVMTI: main-thread Java stack sampler every {}s (ACL_STALL_DIAG)",
           period);
  }
}

// a4l graphics font seam: dlsym'd from libacl_graphics_jni (load_acl_graphics)
// — builds an SkTypeface* handle from a font-file path for
// org.acl.internal.HostBootstrap.nTypefaceFromPath (distinct system font
// families). Null until the graphics lib loads; the native returns 0 then.
jlong (*g_acl_typeface_from_path)(const char*) = nullptr;

// StrictMode thread policy slot
// (android.os.Binder.set/getThreadStrictModePolicy). Per-thread, like the real
// Binder thread-local; no Binder, so it just round-trips in-process.
thread_local jint g_strict_mode_policy = 0;

// Map a Linux evdev scancode to an Android KeyEvent keycode (a small practical
// subset; unmapped keys become KEYCODE_UNKNOWN=0). Mirrors Android's
// Generic.kl.
// maybe_unused: every caller is inside `#if ACL_HAVE_VULKAN && ACL_HAVE_WCS` or
// `#if ACL_GL_PRESENT`, so a build without a presenter has no key source to map
// from and this is legitimately dead there.
[[maybe_unused]] jint acl_evdev_to_android_keycode(std::uint32_t evdev) {
  switch (evdev) {
    case 30:
      return 29;
    case 48:
      return 30;
    case 46:
      return 31;
    case 32:
      return 32;  // A B C D
    case 18:
      return 33;
    case 33:
      return 34;
    case 34:
      return 35;
    case 35:
      return 36;  // E F G H
    case 23:
      return 37;
    case 36:
      return 38;
    case 37:
      return 39;
    case 38:
      return 40;  // I J K L
    case 50:
      return 41;
    case 49:
      return 42;
    case 24:
      return 43;
    case 25:
      return 44;  // M N O P
    case 16:
      return 45;
    case 19:
      return 46;
    case 31:
      return 47;
    case 20:
      return 48;  // Q R S T
    case 22:
      return 49;
    case 47:
      return 50;
    case 17:
      return 51;
    case 45:
      return 52;  // U V W X
    case 21:
      return 53;
    case 44:
      return 54;  // Y Z
    case 2:
      return 8;
    case 3:
      return 9;
    case 4:
      return 10;
    case 5:
      return 11;  // 1 2 3 4
    case 6:
      return 12;
    case 7:
      return 13;
    case 8:
      return 14;
    case 9:
      return 15;  // 5 6 7 8
    case 10:
      return 16;
    case 11:
      return 7;  // 9 0
    case 28:
      return 66;
    case 57:
      return 62;
    case 1:
      return 4;
    case 14:
      return 67;  // ENT SPC ESC->BACK DEL(back)
    case 15:
      return 61;
    case 105:
      return 21;
    case 106:
      return 22;  // TAB LEFT RIGHT
    case 103:
      return 19;
    case 108:
      return 20;
    case 111:
      return 112;  // UP DOWN FORWARD_DEL
    case 102:
      return 122;
    case 107:
      return 123;  // HOME END
    case 42:
      return 59;
    case 54:
      return 60;  // SHIFT L/R
    case 29:
      return 113;
    case 97:
      return 114;  // CTRL L/R
    case 56:
      return 57;
    case 100:
      return 58;  // ALT L/R
    default:
      return 0;
  }
}

// The Android meta-state bit(s) a key contributes while held, keyed off evdev
// scancode then keysym (0 if the key is not a modifier). Tracking these lets
// dispatched KeyEvents carry metaState, without which Shift+Arrow selects
// nothing and Ctrl+shortcuts are inert.
// maybe_unused: as above, called only from the presenter-gated input paths.
[[maybe_unused]] jint acl_modifier_meta_bits(std::uint32_t evdev,
                                             std::uint32_t keysym) {
  switch (evdev) {
    case 42:
      return 0x1 | 0x40;  // LeftShift  -> META_SHIFT_ON | META_SHIFT_LEFT_ON
    case 54:
      return 0x1 | 0x80;  // RightShift -> META_SHIFT_ON | META_SHIFT_RIGHT_ON
    case 29:
      return 0x1000 |
             0x2000;  // LeftCtrl   -> META_CTRL_ON  | META_CTRL_LEFT_ON
    case 97:
      return 0x1000 |
             0x4000;  // RightCtrl  -> META_CTRL_ON  | META_CTRL_RIGHT_ON
    case 56:
      return 0x2 | 0x10;  // LeftAlt    -> META_ALT_ON   | META_ALT_LEFT_ON
    case 100:
      return 0x2 | 0x20;  // RightAlt   -> META_ALT_ON   | META_ALT_RIGHT_ON
    default:
      break;
  }
  switch (keysym) {  // keymap-less / synthetic fallback (X keysyms)
    case 0xffe1:
      return 0x1 | 0x40;
    case 0xffe2:
      return 0x1 | 0x80;  // Shift_L/R
    case 0xffe3:
      return 0x1000 | 0x2000;
    case 0xffe4:
      return 0x1000 | 0x4000;  // Control_L/R
    case 0xffe9:
      return 0x2 | 0x10;
    case 0xffea:
      return 0x2 | 0x20;  // Alt_L/R
    default:
      return 0;
  }
}

// Map an xkb keysym for an editing/function key to an Android keycode, else 0.
// A fallback for the evdev map above: a synthetic key (ACL_TEST_KEYS) or a
// keymap-less compositor may deliver a keysym with no evdev scancode (keycode
// 0), yet these keys still need an Android keycode to act.
// maybe_unused: as above, called only from the presenter-gated input paths.
[[maybe_unused]] jint acl_keysym_to_android_keycode(std::uint32_t keysym) {
  switch (keysym) {
    case 0xff08:
      return 67;  // BackSpace -> KEYCODE_DEL
    case 0xffff:
      return 112;  // Delete    -> KEYCODE_FORWARD_DEL
    case 0xff0d:   // Return
    case 0xff8d:
      return 66;  // KP_Enter  -> KEYCODE_ENTER
    case 0xff09:
      return 61;  // Tab       -> KEYCODE_TAB
    case 0xff1b:
      return 4;  // Escape    -> KEYCODE_BACK (desktop/emulator convention: no
                 // HW back key)
    case 0xff51:
      return 21;  // Left
    case 0xff53:
      return 22;  // Right
    case 0xff52:
      return 19;  // Up
    case 0xff54:
      return 20;  // Down
    case 0xff50:
      return 122;  // Home
    case 0xff57:
      return 123;  // End
    // Modifiers must reach the editor as their real keycodes: TextView's
    // selection (ArrowKeyMovement- Method.isSelecting) reads the shift state
    // MetaKeyKeyListener records from a KEYCODE_SHIFT_LEFT down, NOT the arrow
    // event's metaState. Without this a keymap-less/synthetic Shift is UNKNOWN
    // and Shift+Arrow only moves the caret.
    case 0xffe1:
      return 59;  // Shift_L   -> KEYCODE_SHIFT_LEFT
    case 0xffe2:
      return 60;  // Shift_R   -> KEYCODE_SHIFT_RIGHT
    case 0xffe3:
      return 113;  // Control_L -> KEYCODE_CTRL_LEFT
    case 0xffe4:
      return 114;  // Control_R -> KEYCODE_CTRL_RIGHT
    case 0xffe9:
      return 57;  // Alt_L     -> KEYCODE_ALT_LEFT
    case 0xffea:
      return 58;  // Alt_R     -> KEYCODE_ALT_RIGHT
    default:
      return 0;
  }
}

// A monotonic timestamp (ns) for MotionEvent/KeyEvent times.
std::uint64_t present_now_ns() {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ull +
         static_cast<std::uint64_t>(ts.tv_nsec);
}

// The time an input event carries: milliseconds on CLOCK_MONOTONIC, which is
// SystemClock.uptimeMillis(). MotionEvent keeps its times in nanoseconds as a
// signed 64-bit count, so a time handed over in nanoseconds overflows there.
// Where it lands depends on the uptime: far in the future, or in the past, and
// then a GestureDetector's long-press message (sent "at down time + timeout")
// runs at once and every tap is a long press.
// maybe_unused: called only from the presenter-gated input paths.
[[maybe_unused]] std::int64_t input_now_ms() {
  return static_cast<std::int64_t>(present_now_ns() / 1000000ull);
}

// A monotonic anchor initialized at TU load (~process start), so the first
// presented frame can report cold-start time-to-first-frame — the metric that
// separates imageless-JIT from a boot-image (which AOT-compiles + preverifies
// the framework the app-launch path runs before any JIT warmup).
const std::uint64_t g_proc_start_ns = present_now_ns();

// The uid Java sees as its own: what Process.myUid() returns, and so what
// Binder.getCallingUid() returns for a call made in the process.
std::atomic<jint> g_java_uid{0};

// The uid org.acl.internal.AclOs gives Java in place of the host user's: the
// application uid ACL_APP_UID names (10000-19999), else 10000 for a host uid
// below that, else the host uid. Kept to AclOs's rule, as Process.myUid()
// comes from there and the two must agree.
jint java_uid(uid_t real) {
  constexpr long kFirst = 10000, kLast = 19999;
  if (const char* e = std::getenv("ACL_APP_UID"); e != nullptr && *e != '\0') {
    char* end = nullptr;
    errno = 0;
    const long v = std::strtol(e, &end, 10);
    if (errno == 0 && *end == '\0' && v >= kFirst && v <= kLast)
      return static_cast<jint>(v);
  }
  return real < kFirst ? static_cast<jint>(kFirst) : static_cast<jint>(real);
}

// The calling identity of a Binder call this thread is answering, as
// clearCallingIdentity gives it: uid << 32 | pid. -1: none, so the caller is
// the process itself. BinderLink sets it for a call from another process.
thread_local std::int64_t t_calling_identity = -1;

// The density (dpi) a4l reports to apps, defaulting to the compositor-derived
// svc value (160*scale). Apps choose phone vs tablet layouts from
// smallestWidthDp = min(w,h)px / density: at density 1.0 a 1280x800 window is
// 800dp = XLARGE/tablet (Telegram shows a centered multi-pane intro whose
// ViewPager gets awkward gesture routing), whereas a real phone at that
// resolution is ~2-3x density → ~400dp → NORMAL, the full-screen swipeable
// layout apps primarily target. ACL_DENSITY_DPI overrides it.
int acl_density_dpi() {
  static const int ov = [] {
    const char* e = std::getenv("ACL_DENSITY_DPI");
    const int v = e != nullptr ? std::atoi(e) : 0;
    return v > 0 ? v : 0;
  }();
  return ov != 0 ? ov : static_cast<int>(svc::window().density_dpi());
}

// wm::set_window_limit. An app's GL is drawn at the size of its window, and
// the driver has a largest size: on a Raspberry Pi 5 it is 4096, and Mesa
// crashed when Google Maps drew to a window 5120 wide. Asked of the driver
// only for a window over 4096, as that takes a GL device and no GPU a4l runs
// on has less. ACL_GL_MAX_WINDOW sets the limit, for tests.
int gl_window_limit([[maybe_unused]] int pixels) {
  static const int ov = [] {
    const char* e = std::getenv("ACL_GL_MAX_WINDOW");
    return e != nullptr ? std::max(std::atoi(e), 0) : 0;
  }();
  if (ov > 0)
    return ov;
#if ACL_HAVE_GL
  if (pixels > 4096) {
    if (const gfx::GlDevice* dev = acl_fallback_gbm_device())
      return dev->max_window();
  }
#endif
  return 0;
}

// The display as the app is told of it at start: at the scale a window that
// fills it is drawn at.
void fit_display(int* w, int* h, int* scale_120) {
  wm::set_window_limit(gl_window_limit);
  if (*w <= 0 || *h <= 0 || *scale_120 <= 0)
    return;
  const double units = 120.0 / *scale_120;
  const int scale =
      wm::scale_within(wm::window_limit(std::max(*w, *h)), *scale_120,
                       static_cast<int>(std::lround(*w * units)),
                       static_cast<int>(std::lround(*h * units)));
  if (scale == *scale_120)
    return;
  log::i(kTag,
         "the display is drawn at scale {:.2f}, not {:.2f}: GL draws no "
         "more than {} pixels",
         scale / 120.0, *scale_120 / 120.0, wm::window_limit(std::max(*w, *h)));
  *w = static_cast<int>(std::lround(*w * units * scale / 120.0));
  *h = static_cast<int>(std::lround(*h * units * scale / 120.0));
  *scale_120 = scale;
}

// MotionEvent's action for a pointer input, with the finger it is about.
jint motion_action(const wm::PointerInput& p) {
  const jint index = static_cast<jint>(p.index) << 8;
  switch (p.action) {
    case wm::PointerInput::Action::Down:
      return 0;
    case wm::PointerInput::Action::Up:
      return 1;
    case wm::PointerInput::Action::Move:
      return 2;
    case wm::PointerInput::Action::Cancel:
      return 3;
    case wm::PointerInput::Action::PointerDown:
      return 5 | index;
    case wm::PointerInput::Action::PointerUp:
      return 6 | index;
  }
  return 2;
}

// The MotionEvent of a pointer input, which HostBootstrap.touchEvent makes: of
// the touchscreen, with each finger's id. Null, with no exception left, if none
// could be made. Without that class, obtain() of `cls` makes one of a single
// pointer that names no device.
jobject obtain_motion(JNIEnv* env,
                      jclass cls,
                      jmethodID obtain,
                      const wm::PointerInput& p,
                      jlong down_time,
                      jlong now) {
  struct Maker {
    jclass cls = nullptr;
    jmethodID make = nullptr;
  };
  // One VM for the process; looked up once, as moves come at the touch rate.
  static const Maker maker = [env] {
    Maker m;
    if (jclass hb = env->FindClass("org/acl/internal/HostBootstrap")) {
      m.make = env->GetStaticMethodID(hb, "touchEvent",
                                      "(JJI[I[F)Landroid/view/MotionEvent;");
      if (m.make != nullptr)
        m.cls = static_cast<jclass>(env->NewGlobalRef(hb));
      env->DeleteLocalRef(hb);
    }
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    return m;
  }();
  jobject me = nullptr;
  if (maker.cls == nullptr) {
    me = env->CallStaticObjectMethod(cls, obtain, down_time, now,
                                     motion_action(p), static_cast<jfloat>(p.x),
                                     static_cast<jfloat>(p.y), 0);
  } else {
    const jsize n = p.count == 0 ? 1 : p.count;
    jintArray ids = env->NewIntArray(n);
    jfloatArray xy = ids != nullptr ? env->NewFloatArray(2 * n) : nullptr;
    if (xy != nullptr) {
      for (jsize i = 0; i < n; ++i) {
        jint id = 0;
        jfloat at[2] = {static_cast<jfloat>(p.x), static_cast<jfloat>(p.y)};
        if (p.count != 0) {
          const auto& c = p.contacts[static_cast<std::size_t>(i)];
          id = c.id;
          // One finger alone is where the input says, as before.
          if (n > 1 || id != 0) {
            at[0] = c.x;
            at[1] = c.y;
          }
        }
        env->SetIntArrayRegion(ids, i, 1, &id);
        env->SetFloatArrayRegion(xy, 2 * i, 2, at);
      }
      me = env->CallStaticObjectMethod(maker.cls, maker.make, down_time, now,
                                       motion_action(p), ids, xy);
    }
    env->DeleteLocalRef(xy);
    env->DeleteLocalRef(ids);
  }
  if (env->ExceptionCheck() == JNI_TRUE) {
    env->ExceptionClear();
    return nullptr;
  }
  return me;
}

#if ACL_HAVE_VULKAN && ACL_HAVE_WCS
// ── Looper-driven present (approach A): native seam for
// org.acl.internal.PresentDriver ── The Java driver owns Looper.loop() and the
// Choreographer; these natives expose the wm presenter primitives, the GPU
// begin/end-frame, and the vsync-delivery hooks so a real Android frame loop
// drives dma-buf submission. See docs/looper-driven-present.md.

// Mirror of libacl_graphics_jni's AclDmabuf (the GPU end-frame output
// descriptor).
struct PresentDmabuf {
  int fd;
  std::uint32_t width, height, plane_count;
  std::uint32_t offsets[4], strides[4];
  std::uint64_t modifier;
  std::uint32_t drm_format;
};

// Per-window native state for PresentDriver; its address is the jlong `s`
// handed to Java.
struct RenderThread;  // per-window GPU render thread (deferred-present split);
                      // defined below

struct PresentSession {
  // The display's scale changed and the app has not been told its density
  // yet (take_display_scale, view_session_resize). Present thread.
  bool density_changed = false;
  // The on-screen keyboard was asked for, and when it was last sent away: a
  // window that gets lower meanwhile has the keyboard under it
  // (view_session_resize). `keyboard_size`: it is lower for that now.
  bool ime_asked = false;
  std::chrono::steady_clock::time_point ime_dropped{};
  bool keyboard_size = false;
  std::unique_ptr<wm::IPresenter> presenter;
  std::unique_ptr<RenderThread>
      rthread;  // owns all GrContext work when deferred (ACL_PRESENT_RT)
  bool deferred =
      false;  // ACL_PRESENT_RT: record on UI thread, render on rthread
  bool swapchain_asked =
      false;  // ACL_PRESENT_SWAPCHAIN: the graphics library has the toplevel
  bool swapchain_offered = false;  // the library has the toplevel, to use if
                                   // its dma-bufs are no good
  bool egl_window_asked = false;   // ACL_PRESENT_EGL: present through EGL
#if ACL_HAVE_GL
  std::unique_ptr<gfx::EglBlit> egl_blit;  // made at the first frame
#endif
  bool rt_bootstrapped =
      false;  // first deferred frame renders sync to arm the vsync loop
  JavaVM* vm = nullptr;
  jobject view = nullptr;  // global ref to the decor View
  jobject canvas =
      nullptr;  // global ref to the RecordingCanvas over the GPU SkCanvas
  jobject root_node =
      nullptr;  // global ref to the present-root RenderNode backing `canvas`
  int w = 0, h = 0;
  jint wspec = 0, hspec = 0;  // MeasureSpec.EXACTLY(w/h)
  long (*gpu_begin)(int, int) = nullptr;
  bool (*gpu_end)(int, PresentDmabuf*) = nullptr;
  void (*deliver_vsync)(JNIEnv*, jlong) = nullptr;
  int (*vsync_pending)() = nullptr;
  void (*vsync_set_immediate)(int) = nullptr;
  jmethodID m_measure = nullptr, m_gmw = nullptr, m_gmh = nullptr,
            m_layout = nullptr, m_draw = nullptr;
  // The root's ViewTreeObserver, called as ViewRootImpl calls it (nTraverse).
  jmethodID m_layout_requested = nullptr;  // View.isLayoutRequested
  jmethodID m_tree_observer = nullptr;     // HostBootstrap.dispatchTreeObserver
  // The windows of the Activities on screen under a translucent top one
  // (HostBootstrap.layoutUnderlays, drawUnderlays).
  jmethodID m_layout_underlays = nullptr;
  // HostBootstrap.layoutBegins/layoutEnds: around a window's layout, a layout a
  // view asks for during it is kept for the next frame.
  jmethodID m_layout_begins = nullptr;
  jmethodID m_layout_ends = nullptr;
  jmethodID m_draw_underlays = nullptr;
  bool global_layout_due = true;  // a root no traversal has reported yet
  jclass motionevent_cls = nullptr, keyevent_cls = nullptr;  // global refs
  jmethodID me_obtain = nullptr, me_recycle = nullptr, ke_obtain = nullptr;
  jmethodID me_set_source = nullptr;  // MotionEvent.setSource(int)
  jmethodID ke_obtain_meta =
      nullptr;  // KeyEvent(downTime,eventTime,action,code,repeat,metaState)
  jint meta_state = 0;  // live modifier bitmask (META_SHIFT_ON|META_CTRL_ON|…)
  jint sel_anchor =
      -1;  // fixed end of a Shift+move selection (-1 = none in progress)
  std::uint64_t in_ts =
      0;  // present_now_ns of an input not yet reflected in a present
  std::uint64_t in_frame = 0;  // s->frames when that input arrived
  bool in_pending = false;  // an input is awaiting the present that reflects it
  jmethodID dispatch_touch = nullptr, dispatch_key = nullptr;
  jclass hostbootstrap_cls = nullptr;  // global ref
  jmethodID route_overlay_touch =
      nullptr;  // HostBootstrap.routeOverlayTouch(MotionEvent)Z
  // HostBootstrap.keyWindow()View: the Dialog over the Activity that takes keys
  // and typed text, or null for the Activity's own window.
  jmethodID key_window = nullptr;
  // A swipe in from the left or right edge is the back action (BackGesture).
  // Off with ACL_BACK_GESTURE=0.
  wm::BackGesture back_gesture;
  bool back_gesture_on = true;
  bool back_replay = false;  // delivering what the gesture let through
  wm::InputGate input_gate;  // nothing while the user is asked
  // A touchscreen's moves wait for the frame (TouchResampler), once the loop
  // has said that it asks for them (nInputFrame). Off with
  // ACL_TOUCH_RESAMPLE=0.
  wm::TouchResampler touch_moves;
  bool touch_by_frame = false;
  std::int64_t touch_ns = 0;       // the time of the last touch event handed on
  std::int64_t down_time = 0;      // of the touch in progress, input_now_ms()
  std::int64_t key_down_time = 0;  // of the last key press, input_now_ms()
  std::uint64_t frames = 0;        // presented-frame count (progress evidence)
  // Latest real wp_presentation feedback (present-clock ns / refresh ns / KIND
  // flags), sampled on the present thread (nDispatch, where OnPresented lands)
  // and read by the RenderThread to push into Chromium's WebView Viz output
  // device — so its presentation-time callbacks / pacing get true vsync timing
  // instead of draw-time TimeTicks::Now() + a zero interval. 0 = none yet.
  std::atomic<std::uint64_t> pf_present_ns{0};
  // A tick came while the last frame was still being drawn, and its traversal
  // is yet to run (nFrameDone). Present thread.
  bool traversal_owed = false;
  // The frame time last given to the Choreographer, and the one the frame in
  // each slot was drawn for (ACL_FRAME_STATS). Present thread.
  std::uint64_t vsync_ns = 0;
  std::array<std::uint64_t, 4> slot_vsync_ns{};
  std::atomic<std::uint32_t> pf_refresh_ns{0};
  std::atomic<std::uint32_t> pf_flags{0};
  int vsync_fd =
      -1;  // GL mode: timerfd clocking Choreographer vsync (Mesa owns commit)
  bool is_gl = false;  // GL mode: no Skia presenter / nTraverse; Mesa renders
                       // the toplevel
};

// Lays out `view` at w x h, the top of a window a4l attached itself, with its
// ViewRootImpl saying it is in layout, so that a layout a view asks for during
// the pass is kept for the next frame's (HostBootstrap.layoutBegins/Ends).
void layout_window(JNIEnv* env,
                   PresentSession* s,
                   jobject view,
                   jint w,
                   jint h) {
  if (s->m_layout_begins != nullptr && s->hostbootstrap_cls != nullptr)
    env->CallStaticVoidMethod(s->hostbootstrap_cls, s->m_layout_begins, view);
  if (env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();
  env->CallVoidMethod(view, s->m_layout, 0, 0, w, h);
  // The pass may have thrown; the window is said to be out of layout all the
  // same, and the exception is left for the caller as before.
  jthrowable pending = env->ExceptionOccurred();
  if (pending != nullptr)
    env->ExceptionClear();
  if (s->m_layout_ends != nullptr && s->hostbootstrap_cls != nullptr)
    env->CallStaticVoidMethod(s->hostbootstrap_cls, s->m_layout_ends, view);
  if (env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();
  if (pending != nullptr) {
    env->Throw(pending);
    env->DeleteLocalRef(pending);
  }
}

// Per-window RenderThread: owns ALL GrContext/Vulkan work (gpu_begin clear +
// present picture replay + gpu_end flush/copy), so the present/UI thread does
// zero GrContext work — GrDirectContext is single-threaded, and the device is
// created + used only on this thread. The WebView functor's draw_vk (Chromium
// HardwareRenderer::Draw) therefore executes HERE, off the UI thread — the
// whole point of the split. Step 2 runs it SYNCHRONOUSLY (present thread posts
// a frame, blocks for the dma-buf); Step 3 will run it one frame behind so the
// UI thread never blocks (unblocking the WebView producer/consumer pipeline).
// See webview-renderthread-fix.
struct RenderThread {
  PresentSession* s = nullptr;
  std::thread th;
  std::mutex mu;
  std::condition_variable cv_job, cv_done;
  int w = 0, h = 0, bufidx = 0;  // job params (set under mu before notify)
  PresentDmabuf out{};           // last completed frame's dma-buf
  int out_bufidx =
      0;  // the ping-pong slot it was rendered into (pin submit to it)
  bool out_ok = false;
  bool out_begun = false;  // the GPU took the last frame, drawn or not
  bool has_job = false, in_progress = false, completed_new = false,
       quit = false;
  // The present thread found a frame still being drawn at its tick and waits
  // for the end of it: said on `done_fd`, and only then, so that a frame in
  // time wakes nothing.
  bool tell_done = false;
  int done_fd = -1;

  RenderThread() = default;
  RenderThread(const RenderThread&) = delete;
  RenderThread& operator=(const RenderThread&) = delete;
  ~RenderThread() {
    if (done_fd >= 0)
      ::close(done_fd);
  }
  void start(PresentSession* sess) {
    s = sess;
    done_fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    th = std::thread([this] { loop(); });
  }
  void loop() {
    // The WebView functor's draw_vk (bionic code) runs on this thread via
    // call_bionic's RunScope, which needs a bionic TCB. Create it up front
    // (this only mints the TCB; the running %fs stays glibc for Skia/Vulkan —
    // RunScope swaps per functor call). Surfaces attach failures explicitly.
    if (auto* rt = acl::ndk::BionicRuntime::get()) {
      std::string why;
      if (rt->attach_current_thread(&why) == 0)
        acl::log::w(kTag, "RenderThread: bionic attach failed: {}", why);
      else
        acl::log::i(kTag, "RenderThread: attached to bionic");
    } else {
      acl::log::w(kTag, "RenderThread: BionicRuntime not available");
    }
    for (;;) {
      int W, H, buf;
      {
        std::unique_lock<std::mutex> lk(mu);
        cv_job.wait(lk, [this] { return has_job || quit; });
        if (quit)
          break;
        has_job = false;
        in_progress = true;
        W = w;
        H = h;
        buf = bufidx;
      }
      // All GrContext work on this thread: clear (+ lazy device/GrContext
      // creation on first call), then replay the recorded present picture +
      // flush + copy to dma-buf. The WebView functor's draw_vk
      // (HardwareRenderer::Draw, which BLOCKS on the renderer's frame) runs
      // inside gpu_end here — off the UI thread, so the UI keeps ticking the
      // Choreographer/begin-frames.
      bool ok = false;
      PresentDmabuf f{};
      // Forward the host compositor's real wp_presentation feedback (sampled on
      // the present thread) into Chromium's WebView Viz output device on THIS
      // thread, before the functor's draw_vk inside gpu_end runs its
      // SwapBuffers/CallFeedback — so WebView pacing/presentation callbacks get
      // true vsync timing instead of draw-time TimeTicks::Now() + a zero
      // interval. WORK IN PROGRESS, opt-in via ACL_PRESENT_FEEDBACK (the
      // Chromium consumer is gated on the same env): the push is proven to
      // reach plat_support with real values, but enabling it currently
      // correlates with a present-loop stall under investigation, so it is off
      // by default. See webview-renderthread-fix.
      static const bool acl_pf_enabled =
          std::getenv("ACL_PRESENT_FEEDBACK") != nullptr;
      if (acl_pf_enabled) {
        if (const std::uint64_t pn =
                s->pf_present_ns.load(std::memory_order_relaxed);
            pn != 0) {
          acl_webview_functor_vk_set_present_timing(
              static_cast<std::int64_t>(pn),
              static_cast<std::int64_t>(
                  s->pf_refresh_ns.load(std::memory_order_relaxed)),
              s->pf_flags.load(std::memory_order_relaxed));
        }
      }
      test_delay();
      const bool begun = s->gpu_begin != nullptr && s->gpu_begin(W, H) != 0;
      if (begun && s->gpu_end != nullptr)
        ok = s->gpu_end(buf, &f);
      {
        std::lock_guard<std::mutex> lk(mu);
        out = f;
        out_bufidx = buf;
        out_ok = ok;
        out_begun = begun;
        in_progress = false;
        completed_new = true;
        if (std::exchange(tell_done, false) && done_fd >= 0)
          (void)::eventfd_write(done_fd, 1);
      }
      cv_done.notify_one();
    }
#if ACL_GL_PRESENT
    // Drawn with OpenGL ES, the windows of a process share one context, and it
    // is current here. Left so, it belongs to a thread that is gone, and the
    // thread of the next window is refused it.
    eglReleaseThread();
#endif
  }
  // DIAG: ACL_TEST_RENDER_MS="5,20" makes the frames take that much longer,
  // in turn.
  static void test_delay() {
    static const std::vector<int> ms = [] {
      std::vector<int> v;
      const char* p = std::getenv("ACL_TEST_RENDER_MS");
      while (p != nullptr && *p != '\0') {
        char* end = nullptr;
        const long n = std::strtol(p, &end, 10);
        if (end == p)
          break;
        v.push_back(static_cast<int>(std::clamp(n, 0L, 1000L)));
        p = *end == ',' ? end + 1 : end;
      }
      return v;
    }();
    static std::atomic<std::size_t> next{0};
    if (!ms.empty())
      std::this_thread::sleep_for(
          std::chrono::milliseconds(ms[next.fetch_add(1) % ms.size()]));
  }
  // Post + block until the frame is rendered (used ONCE to bootstrap the vsync
  // loop — keepalive is a no-op until the first real submit, so the first frame
  // must render+submit synchronously).
  bool render_sync(int W, int H, int buf, PresentDmabuf* f) {
    post(W, H, buf);
    std::unique_lock<std::mutex> lk(mu);
    cv_done.wait(lk, [this] { return completed_new; });
    completed_new = false;
    if (f != nullptr)
      *f = out;
    return out_ok;
  }
  // After render_sync: whether the GPU could begin the frame at all.
  bool begun() {
    std::lock_guard<std::mutex> lk(mu);
    return out_begun;
  }
  // Is the RenderThread rendering (or about to)? The UI thread must NOT block
  // on it — it skips the tick (keepalive) so the Looper/Choreographer keeps
  // driving the renderer's begin-frames.
  bool busy() {
    std::lock_guard<std::mutex> lk(mu);
    return has_job || in_progress;
  }
  // busy(), and if so the end of the frame is told on `done_fd`.
  bool busy_tell_done() {
    std::lock_guard<std::mutex> lk(mu);
    const bool b = has_job || in_progress;
    if (b)
      tell_done = true;
    return b;
  }
  // Non-blocking: hand back the last completed frame's dma-buf + the slot it
  // was rendered into (once). Returns false if none new.
  bool take_completed(PresentDmabuf* f, int* slot) {
    std::lock_guard<std::mutex> lk(mu);
    if (!completed_new)
      return false;
    completed_new = false;
    if (!out_ok)
      return false;
    if (f != nullptr)
      *f = out;
    if (slot != nullptr)
      *slot = out_bufidx;
    return true;
  }
  // Non-blocking: start rendering the just-taken present picture into `buf`.
  // Caller must have snapshotted the picture
  // (acl_graphics_present_take_for_render) first and confirmed !busy().
  void post(int W, int H, int buf) {
    {
      std::lock_guard<std::mutex> lk(mu);
      w = W;
      h = H;
      bufidx = buf;
      has_job = true;
    }
    cv_job.notify_one();
  }
  void stop() {
    {
      std::lock_guard<std::mutex> lk(mu);
      quit = true;
    }
    cv_job.notify_one();
    if (th.joinable())
      th.join();
  }
};

// The current thread's JNIEnv (input callbacks run on the main thread during
// nDispatch, but were created in nOpen — re-fetch rather than capture a
// possibly-stale env).
JNIEnv* present_env(PresentSession* s) {
  JNIEnv* e = nullptr;
  if (s != nullptr && s->vm != nullptr)
    s->vm->GetEnv(reinterpret_cast<void**>(&e), JNI_VERSION_1_6);
  return e;
}

// The window that takes keys and typed text (HostBootstrap.keyWindow): the
// topmost Dialog over the Activity that can take focus, as Android gives the
// focused window its keys; else the Activity's own. Taps went to a Dialog
// (routeOverlayTouch) while keys and text went to the Activity under it, so a
// date dialog's field took no typing. Holds a local reference.
struct KeyWindow {
  JNIEnv* env;
  jobject view = nullptr;
  KeyWindow(PresentSession* s, JNIEnv* e) : env(e) {
    if (s->key_window != nullptr && s->hostbootstrap_cls != nullptr) {
      view = env->CallStaticObjectMethod(s->hostbootstrap_cls, s->key_window);
      if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
        view = nullptr;
      }
    }
    if (view == nullptr)
      view = env->NewLocalRef(s->view);
  }
  ~KeyWindow() {
    if (view != nullptr)
      env->DeleteLocalRef(view);
  }
  KeyWindow(const KeyWindow&) = delete;
  KeyWindow& operator=(const KeyWindow&) = delete;
};

// Asks the presenter for the on-screen keyboard, or sends it away. Present
// thread.
void ask_ime(PresentSession* s, bool visible) {
  if (s->ime_asked && !visible)
    s->ime_dropped = std::chrono::steady_clock::now();
  s->ime_asked = visible;
  s->presenter->set_ime_visible(visible);  // no-op if unchanged
}

// The keyboard is up, or went so lately that the compositor may still be
// giving the window its size back.
bool ime_up(const PresentSession* s) {
  return s->ime_asked || std::chrono::steady_clock::now() - s->ime_dropped <
                             std::chrono::seconds(1);
}

// Sync the compositor's text-input to the currently-focused view. Called after
// each input event: when a tap moves focus onto a text editor (EditText /
// Compose TextField, i.e. View .onCheckIsTextEditor() == true) this is a FRESH
// enable — which is what makes the compositor show its on-screen keyboard — and
// a disable when focus leaves text. This mirrors a real app's
// InputMethodManager show/hide, driven by actual view focus (the AOSP IMM
// requestImeShow gate does not function on a4l's hollow ViewRootImpl, so a4l
// drives it from focus directly).
void present_sync_ime_focus(PresentSession* s) {
  JNIEnv* env = present_env(s);
  if (env == nullptr || s->presenter == nullptr || s->view == nullptr)
    return;
  const KeyWindow root(s, env);
  jclass vcls = env->GetObjectClass(root.view);
  jmethodID find_focus =
      vcls ? env->GetMethodID(vcls, "findFocus", "()Landroid/view/View;")
           : nullptr;
  jobject focused =
      find_focus ? env->CallObjectMethod(root.view, find_focus) : nullptr;
  bool want = false;
  if (focused != nullptr) {
    // HostBootstrap.wantsKeyboard: a text editor that has not turned the
    // keyboard off for itself (TextView.setShowSoftInputOnFocus(false), as a
    // calculator's display does). A hostboot.jar without it: any text editor.
    jmethodID wants =
        s->hostbootstrap_cls != nullptr
            ? env->GetStaticMethodID(s->hostbootstrap_cls, "wantsKeyboard",
                                     "(Landroid/view/View;)Z")
            : nullptr;
    if (wants != nullptr) {
      want = env->CallStaticBooleanMethod(s->hostbootstrap_cls, wants,
                                          focused) == JNI_TRUE;
    } else {
      if (env->ExceptionCheck() == JNI_TRUE)
        env->ExceptionClear();
      jclass fcls = env->GetObjectClass(focused);
      jmethodID is_editor =
          fcls ? env->GetMethodID(fcls, "onCheckIsTextEditor", "()Z") : nullptr;
      if (is_editor != nullptr)
        want = env->CallBooleanMethod(focused, is_editor) == JNI_TRUE;
      if (fcls != nullptr)
        env->DeleteLocalRef(fcls);
    }
    env->DeleteLocalRef(focused);
  }
  if (vcls != nullptr)
    env->DeleteLocalRef(vcls);
  if (env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();
  ask_ime(s, want);
}

// An xkb keysym -> its Unicode codepoint if it is a PRINTABLE character
// (Latin-1 direct, or the 0x01000000 direct-unicode range), else 0.
// Function/editing keysyms (Return, BackSpace, arrows, modifiers — the 0xff..
// range) return 0 and are dispatched as KeyEvents instead.
std::uint32_t keysym_to_codepoint(std::uint32_t keysym) {
  if (keysym >= 0x20 && keysym <= 0x7e)
    return keysym;  // ASCII printable
  if (keysym >= 0xa0 && keysym <= 0xff)
    return keysym;  // Latin-1 supplement
  if ((keysym & 0xff000000u) == 0x01000000u)
    return keysym & 0x00ffffffu;  // direct Unicode
  return 0;
}
// Minimal UTF-8 encode of a codepoint.
std::string utf8_encode(std::uint32_t cp) {
  std::string o;
  if (cp < 0x80)
    o.push_back(static_cast<char>(cp));
  else if (cp < 0x800) {
    o.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    o.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    o.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    o.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    o.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    o.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    o.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    o.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    o.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
  return o;
}

// Delete `before` chars behind and `after` chars ahead of the cursor via the
// FOCUSED editor's InputConnection (the same route commitText uses for typed
// text). Returns true iff a focused editor accepted an InputConnection — i.e.
// the deletion was routed to an editor. This is shared by the compositor IME's
// delete_surrounding_text and by physical Backspace/Delete keys, so both edit
// the same buffer that typing fills (a raw KEYCODE_DEL to a hollow-ViewRootImpl
// decor view does not reliably reach a Compose TextField). Caller falls back to
// raw KeyEvent dispatch when this is false (a non-editor view — a game, a
// shortcut — that wants the key itself).
bool present_try_delete_surrounding(PresentSession* s,
                                    JNIEnv* env,
                                    jint before,
                                    jint after) {
  const KeyWindow root(s, env);
  jclass vcls = env->GetObjectClass(root.view);
  jmethodID find_focus =
      vcls ? env->GetMethodID(vcls, "findFocus", "()Landroid/view/View;")
           : nullptr;
  jobject focused =
      find_focus ? env->CallObjectMethod(root.view, find_focus) : nullptr;
  jobject target = focused != nullptr ? focused : root.view;
  jclass fcls = env->GetObjectClass(target);
  jmethodID create_ic =
      fcls ? env->GetMethodID(fcls, "onCreateInputConnection",
                              "(Landroid/view/inputmethod/EditorInfo;)Landroid/"
                              "view/inputmethod/InputConnection;")
           : nullptr;
  jclass ei_cls = env->FindClass("android/view/inputmethod/EditorInfo");
  jmethodID ei_ctor =
      ei_cls ? env->GetMethodID(ei_cls, "<init>", "()V") : nullptr;
  jobject ei = ei_ctor ? env->NewObject(ei_cls, ei_ctor) : nullptr;
  jobject ic = (create_ic != nullptr && ei != nullptr)
                   ? env->CallObjectMethod(target, create_ic, ei)
                   : nullptr;
  bool handled = false;
  if (ic != nullptr) {
    jclass ic_cls = env->GetObjectClass(ic);
    // If text is selected, Backspace/Delete must remove the SELECTION, not a
    // char beside it — deleteSurroundingText(1,0) would wrongly delete the char
    // before the selection. getSelectedText (null/empty when there's no
    // selection) tells us; commitText("",1) replaces a selection with nothing,
    // i.e. deletes it. With no selection, fall back to
    // deleteSurroundingText(before,after).
    jstring sel = nullptr;
    if (jmethodID gsel = ic_cls
                             ? env->GetMethodID(ic_cls, "getSelectedText",
                                                "(I)Ljava/lang/CharSequence;")
                             : nullptr) {
      jobject cs = env->CallObjectMethod(ic, gsel, 0);
      if (env->ExceptionCheck() == JNI_TRUE)
        env->ExceptionClear();
      if (cs != nullptr) {
        jclass cs_cls = env->GetObjectClass(cs);
        jmethodID ts = cs_cls ? env->GetMethodID(cs_cls, "toString",
                                                 "()Ljava/lang/String;")
                              : nullptr;
        sel =
            ts ? static_cast<jstring>(env->CallObjectMethod(cs, ts)) : nullptr;
        if (cs_cls != nullptr)
          env->DeleteLocalRef(cs_cls);
        env->DeleteLocalRef(cs);
      }
    }
    const bool has_selection = sel != nullptr && env->GetStringLength(sel) > 0;
    if (has_selection) {
      jmethodID commit = ic_cls
                             ? env->GetMethodID(ic_cls, "commitText",
                                                "(Ljava/lang/CharSequence;I)Z")
                             : nullptr;
      jstring empty = env->NewStringUTF("");
      if (commit != nullptr) {
        env->CallBooleanMethod(ic, commit, empty, 1);
        handled = true;
      }
      if (empty != nullptr)
        env->DeleteLocalRef(empty);
    } else {
      jmethodID m =
          ic_cls ? env->GetMethodID(ic_cls, "deleteSurroundingText", "(II)Z")
                 : nullptr;
      if (m != nullptr) {
        env->CallBooleanMethod(ic, m, before, after);
        handled = true;
      }
    }
    if (sel != nullptr)
      env->DeleteLocalRef(sel);
    if (ic_cls != nullptr)
      env->DeleteLocalRef(ic_cls);
    env->DeleteLocalRef(ic);
  }
  if (ei != nullptr)
    env->DeleteLocalRef(ei);
  if (ei_cls != nullptr)
    env->DeleteLocalRef(ei_cls);
  if (fcls != nullptr)
    env->DeleteLocalRef(fcls);
  if (focused != nullptr)
    env->DeleteLocalRef(focused);
  if (vcls != nullptr)
    env->DeleteLocalRef(vcls);
  if (env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();
  return handled;
}

// Extend (or start) the focused editor's selection by one unit in `keycode`'s
// direction, via the InputConnection (getExtractedText -> setSelection). a4l
// needs this because the standard TextView key path is inert on host:
// KeyCharacterMap.getKeyboardType() is 0 there, so TextKeyListener picks
// NullKeyListener and never records the shift
// MetaKeyKeyListener/ArrowKeyMovementMethod need — a raw Shift+Arrow only moves
// the caret. s->sel_anchor holds the fixed end across successive Shift+moves.
// keycode: 21=Left 22=Right 122=MOVE_HOME 123=MOVE_END. Returns true iff routed
// to an editor.
bool present_try_extend_selection(PresentSession* s,
                                  JNIEnv* env,
                                  jint keycode) {
  const KeyWindow root(s, env);
  jclass vcls = env->GetObjectClass(root.view);
  jmethodID find_focus =
      vcls ? env->GetMethodID(vcls, "findFocus", "()Landroid/view/View;")
           : nullptr;
  jobject focused =
      find_focus ? env->CallObjectMethod(root.view, find_focus) : nullptr;
  jobject target = focused != nullptr ? focused : root.view;
  jclass fcls = env->GetObjectClass(target);
  jmethodID create_ic =
      fcls ? env->GetMethodID(fcls, "onCreateInputConnection",
                              "(Landroid/view/inputmethod/EditorInfo;)Landroid/"
                              "view/inputmethod/InputConnection;")
           : nullptr;
  jclass ei_cls = env->FindClass("android/view/inputmethod/EditorInfo");
  jmethodID ei_ctor =
      ei_cls ? env->GetMethodID(ei_cls, "<init>", "()V") : nullptr;
  jobject ei = ei_ctor ? env->NewObject(ei_cls, ei_ctor) : nullptr;
  jobject ic = (create_ic != nullptr && ei != nullptr)
                   ? env->CallObjectMethod(target, create_ic, ei)
                   : nullptr;
  bool handled = false;
  if (ic != nullptr) {
    jclass ic_cls = env->GetObjectClass(ic);
    jclass req_cls =
        env->FindClass("android/view/inputmethod/ExtractedTextRequest");
    jmethodID req_ctor =
        req_cls ? env->GetMethodID(req_cls, "<init>", "()V") : nullptr;
    jobject req = req_ctor ? env->NewObject(req_cls, req_ctor) : nullptr;
    jmethodID get_et =
        ic_cls
            ? env->GetMethodID(
                  ic_cls, "getExtractedText",
                  "(Landroid/view/inputmethod/ExtractedTextRequest;I)Landroid/"
                  "view/inputmethod/ExtractedText;")
            : nullptr;
    jobject et = (get_et != nullptr && req != nullptr)
                     ? env->CallObjectMethod(ic, get_et, req, 0)
                     : nullptr;
    if (et != nullptr) {
      jclass et_cls = env->GetObjectClass(et);
      jint selS =
          env->GetIntField(et, env->GetFieldID(et_cls, "selectionStart", "I"));
      jint selE =
          env->GetIntField(et, env->GetFieldID(et_cls, "selectionEnd", "I"));
      jobject textcs = env->GetObjectField(
          et, env->GetFieldID(et_cls, "text", "Ljava/lang/CharSequence;"));
      std::u16string text16;
      if (textcs != nullptr) {
        jclass cs_cls = env->GetObjectClass(textcs);
        jmethodID m_ts =
            env->GetMethodID(cs_cls, "toString", "()Ljava/lang/String;");
        jstring js =
            m_ts ? static_cast<jstring>(env->CallObjectMethod(textcs, m_ts))
                 : nullptr;
        if (js != nullptr) {
          const jchar* jc = env->GetStringChars(js, nullptr);
          text16.assign(reinterpret_cast<const char16_t*>(jc),
                        env->GetStringLength(js));
          env->ReleaseStringChars(js, jc);
          env->DeleteLocalRef(js);
        }
        env->DeleteLocalRef(cs_cls);
      }
      const jint len = static_cast<jint>(text16.size());
      if (selS >= 0 && selE >= 0 && selS <= len && selE <= len) {
        // The anchor is the end NOT moving. Reuse it across a run of
        // Shift+moves; re-seat it when it no longer matches either current end
        // (a fresh selection, incl. a collapsed caret => selS).
        jint anchor = s->sel_anchor;
        if (anchor < 0 || (anchor != selS && anchor != selE))
          anchor = selS;
        jint active = (selS == anchor) ? selE : selS;
        switch (keycode) {
          case 21:
            if (active > 0)
              --active;
            break;  // DPAD_LEFT
          case 22:
            if (active < len)
              ++active;
            break;  // DPAD_RIGHT
          case 122:
            while (active > 0 && text16[active - 1] != u'\n')
              --active;
            break;  // MOVE_HOME
          case 123:
            while (active < len && text16[active] != u'\n')
              ++active;
            break;  // MOVE_END
          default:
            break;
        }
        jmethodID set_sel =
            ic_cls ? env->GetMethodID(ic_cls, "setSelection", "(II)Z")
                   : nullptr;
        if (set_sel != nullptr) {
          env->CallBooleanMethod(ic, set_sel, anchor, active);
          s->sel_anchor = anchor;
          handled = true;
        }
      }
      if (textcs != nullptr)
        env->DeleteLocalRef(textcs);
      env->DeleteLocalRef(et_cls);
      env->DeleteLocalRef(et);
    }
    if (req != nullptr)
      env->DeleteLocalRef(req);
    if (req_cls != nullptr)
      env->DeleteLocalRef(req_cls);
    env->DeleteLocalRef(ic_cls);
    env->DeleteLocalRef(ic);
  }
  if (ei != nullptr)
    env->DeleteLocalRef(ei);
  if (ei_cls != nullptr)
    env->DeleteLocalRef(ei_cls);
  if (fcls != nullptr)
    env->DeleteLocalRef(fcls);
  if (focused != nullptr)
    env->DeleteLocalRef(focused);
  if (vcls != nullptr)
    env->DeleteLocalRef(vcls);
  if (env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();
  return handled;
}

// Deliver a compositor pointer/key event to the decor View (native side of
// MotionEvent/ KeyEvent). Runs synchronously inside presenter->dispatch() on
// the main thread.
// The system back action: the top Activity's onBackPressed, which the app
// takes or which finishes the Activity (HostBootstrap.dispatchBack).
void present_back(JNIEnv* env) {
  if (jclass hb = env->FindClass("org/acl/internal/HostBootstrap")) {
    if (jmethodID m = env->GetStaticMethodID(hb, "dispatchBack", "()V"))
      env->CallStaticVoidMethod(hb, m);
    env->DeleteLocalRef(hb);
  }
  if (env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();
}

// The home action: the app steps aside (HostBootstrap.goHome).
void present_home(JNIEnv* env) {
  if (jclass hb = env->FindClass("org/acl/internal/HostBootstrap")) {
    if (jmethodID m = env->GetStaticMethodID(hb, "goHome", "()V"))
      env->CallStaticVoidMethod(hb, m);
    env->DeleteLocalRef(hb);
  }
  if (env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();
}

// Whether the app can step aside and be brought back: asked when a finger
// comes down at the bottom edge, and the edge is the app's where it cannot.
bool present_can_step_aside(JNIEnv* env) {
  bool can = false;
  if (jclass hb = env->FindClass("org/acl/internal/HostBootstrap")) {
    if (jmethodID m = env->GetStaticMethodID(hb, "canStepAside", "()Z"))
      can = env->CallStaticBooleanMethod(hb, m) == JNI_TRUE;
    env->DeleteLocalRef(hb);
  }
  if (env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();
  return can;
}

// `at_ns`: when it happened, on present_now_ns()'s clock. 0: now.
void present_deliver_input(PresentSession* s,
                           const wm::InputEvent& ev,
                           std::int64_t at_ns = 0) {
  if (!s->back_replay && !s->input_gate.pass(ev, wm::shown_window().asking()))
    return;
  JNIEnv* env = present_env(s);
  if (env == nullptr)
    return;
  if (const auto* p = std::get_if<wm::PointerInput>(&ev)) {
    // A finger's swipe in from an edge is the back action, on a screen with
    // no back key. The edge is Android's default for the gesture, 24 dp, as a
    // share of a phone's width; the swipe is half as long again. One up from
    // the bottom edge is the home action (BackGesture).
    if (p->count > 0 && s->back_gesture_on && !s->back_replay && s->w > 0) {
      const float edge =
          std::clamp(static_cast<float>(s->w) / 15.0F, 24.0F, 64.0F);
      const auto height = static_cast<float>(s->h);
      const bool home_on = p->action == wm::PointerInput::Action::Down &&
                           p->count == 1 && p->y >= height - edge &&
                           present_can_step_aside(env);
      const wm::BackGesture::Out out = s->back_gesture.take(
          *p, static_cast<float>(s->w), edge, edge * 1.5F, height, home_on);
      if (out.back) {
        log::i(kTag, "input: a swipe in from the edge: back");
        present_back(env);
      }
      if (out.home) {
        log::i(kTag, "input: a swipe up from the bottom edge: home");
        present_home(env);
      }
      s->back_replay = true;
      for (std::size_t i = 0; i < out.count; ++i)
        present_deliver_input(s, wm::InputEvent{out.pass[i]}, at_ns);
      s->back_replay = false;
      return;
    }
    if (s->motionevent_cls == nullptr || s->me_obtain == nullptr ||
        s->dispatch_touch == nullptr)
      return;
    const std::int64_t at_ms = at_ns != 0 ? at_ns / 1000000 : input_now_ms();
    const jint action = motion_action(*p);
    if (action == 0) {
      s->down_time = at_ms;
      s->sel_anchor = -1;
    }  // tap starts a fresh caret
    // Input-latency probe: stamp the first input (Down/Move) not yet reflected
    // in a present; the next present measures a4l's internal input->present
    // latency (see present_submit). Down=0 Move=2.
    if ((action == 0 || action == 2) && !s->in_pending) {
      s->in_ts = present_now_ns();
      s->in_frame = s->frames;
      s->in_pending = true;
    }
    jobject me = obtain_motion(env, s->motionevent_cls, s->me_obtain, *p,
                               static_cast<jlong>(s->down_time),
                               static_cast<jlong>(at_ms));
    if (me != nullptr && s->me_set_source != nullptr) {
      // A touch, as Android's touchscreen reports it. obtain() leaves the
      // source SOURCE_CLASS_POINTER, which no device reports: views do not
      // look, but a game engine reading the event (Unity) drops a touch that
      // came from neither a touchscreen nor a mouse.
      constexpr jint kSourceTouchscreen = 0x00001002;
      env->CallVoidMethod(me, s->me_set_source, kSourceTouchscreen);
      if (env->ExceptionCheck() == JNI_TRUE)
        env->ExceptionClear();
    }
    if (me != nullptr) {
      // A Dialog/PopupWindow overlay, when present, takes input first (it is
      // drawn on top and, if modal, blocks the Activity behind).
      // HostBootstrap.routeOverlayTouch translates the event into the overlay's
      // local space and dispatches it; if it consumes the event, the Activity
      // view is skipped. Absent an overlay it returns false and the Activity
      // gets it.
      jboolean consumed = JNI_FALSE;
      if (s->route_overlay_touch != nullptr && s->hostbootstrap_cls != nullptr)
        consumed = env->CallStaticBooleanMethod(s->hostbootstrap_cls,
                                                s->route_overlay_touch, me);
      if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
        consumed = JNI_FALSE;
      }
      jboolean handled = consumed;
      if (consumed == JNI_FALSE)
        handled = env->CallBooleanMethod(s->view, s->dispatch_touch, me);
      // handled=false means NO view consumed the touch (hit-test missed /
      // non-clickable target); handled=true but "nothing happens" means the
      // onClick ran but its action is unimplemented.
      static int idiag = 0;
      static const bool input_diag = std::getenv("ACL_INPUT_DIAG") != nullptr;
      if (input_diag || idiag < 24) {
        log::i(kTag, "input: pointer action={} ({},{}) t={}ms -> {} handled={}",
               action, p->x, p->y,
               (present_now_ns() - g_proc_start_ns) / 1000000ull,
               consumed == JNI_TRUE ? "overlay" : "activity",
               handled == JNI_TRUE);
        if (!input_diag)
          ++idiag;
      }
      // ACL_INPUT_DIAG: who took the DOWN. handled=true with nothing visibly
      // reacting means a view the user cannot see consumed it.
      if (input_diag && action == 0 && consumed == JNI_FALSE &&
          s->hostbootstrap_cls != nullptr) {
        static jmethodID chain = nullptr;
        if (chain == nullptr) {
          chain =
              env->GetStaticMethodID(s->hostbootstrap_cls, "touchTargetChain",
                                     "(Landroid/view/View;)Ljava/lang/String;");
          if (env->ExceptionCheck() == JNI_TRUE)
            env->ExceptionClear();
        }
        if (chain != nullptr) {
          auto js = static_cast<jstring>(env->CallStaticObjectMethod(
              s->hostbootstrap_cls, chain, s->view));
          if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionClear();
          } else if (js != nullptr) {
            if (const char* c = env->GetStringUTFChars(js, nullptr)) {
              log::i(kTag, "input: target {}", c);
              env->ReleaseStringUTFChars(js, c);
            }
            env->DeleteLocalRef(js);
          }
        }
      }
      if (s->me_recycle != nullptr)
        env->CallVoidMethod(me, s->me_recycle);
      env->DeleteLocalRef(me);
    }
    if (env->ExceptionCheck() == JNI_TRUE) {
      env->ExceptionDescribe();
      env->ExceptionClear();
    }
    present_sync_ime_focus(
        s);  // a tap that focused a text field -> show the OSK
  } else if (const auto* k = std::get_if<wm::KeyInput>(&ev)) {
    // Printable key press -> commit the character to the focused editor's
    // InputConnection (the same path the compositor IME uses), keyed off the
    // xkb keysym. This works without a loadable KeyCharacterMap (a hardware
    // KeyEvent's getUnicodeChar() returns 0 on a4l's host, so the raw-key path
    // inserts nothing). Editing/function keys (Enter, Backspace, arrows) fall
    // through to KeyEvent dispatch below, which handles them via onKeyDown (no
    // char needed).
    const bool key_down = k->action == wm::KeyInput::Action::Down;
    // Maintain the live modifier mask so combos carry metaState (Shift+Arrow
    // selects; without it the movement method only moves the caret). Update
    // before building the KeyEvent so a Shift-down event itself reports
    // META_SHIFT_ON, as on device.
    if (jint mbit = acl_modifier_meta_bits(k->keycode, k->keysym); mbit != 0) {
      if (key_down)
        s->meta_state |= mbit;
      else
        s->meta_state &= ~mbit;
    }
    // Android keycode: prefer the evdev scancode, fall back to the keysym
    // (synthetic / keymap-less).
    jint keycode = acl_evdev_to_android_keycode(k->keycode);
    if (keycode == 0)
      keycode = acl_keysym_to_android_keycode(k->keysym);
    // ACL_TILT_KEYS: drive the synthetic accelerometer from the arrow keys so
    // tilt games (libGDX doodledudette etc.) are playable on a desktop with no
    // real accelerometer. A held arrow = a lean; the arrow is consumed here (a
    // tilt game reads the sensor, not the D-pad). DPAD U/D/L/R = 19/20/21/22.
    static const bool tilt_keys = std::getenv("ACL_TILT_KEYS") != nullptr;
    static const bool tilt_dbg = std::getenv("ACL_TILT_DEBUG") != nullptr;
    if (tilt_dbg)
      std::fprintf(
          stderr, "[acl.tilt] key evdev=%u keysym=0x%x -> keycode=%d down=%d\n",
          k->keycode, k->keysym, keycode, key_down ? 1 : 0);
    if (tilt_keys &&
        (keycode == 19 || keycode == 20 || keycode == 21 || keycode == 22)) {
      static std::atomic<bool> up{false}, down{false}, left{false},
          right{false};
      switch (keycode) {
        case 19:
          up.store(key_down, std::memory_order_relaxed);
          break;
        case 20:
          down.store(key_down, std::memory_order_relaxed);
          break;
        case 21:
          left.store(key_down, std::memory_order_relaxed);
          break;
        case 22:
          right.store(key_down, std::memory_order_relaxed);
          break;
      }
      constexpr float kAmt = 0.6f;  // ~37° lean while a key is held —
                                    // responsive without pinning to 1g
      const float tx = (right.load(std::memory_order_relaxed) ? kAmt : 0.0f) -
                       (left.load(std::memory_order_relaxed) ? kAmt : 0.0f);
      const float ty = (down.load(std::memory_order_relaxed) ? kAmt : 0.0f) -
                       (up.load(std::memory_order_relaxed) ? kAmt : 0.0f);
      acl_sensor_kbd_tilt(tx, ty);  // svc/sensor, same binary (see the extern
                                    // "C" decl near the top)
      if (tilt_dbg)
        std::fprintf(stderr, "[acl.tilt] -> accel tilt tx=%.2f ty=%.2f\n", tx,
                     ty);
      return;  // consume the arrow
    }
    // KEYCODE_BACK: a4l drives the system back action itself
    // (HostBootstrap.dispatchBack -> top activity onBackPressed -> app
    // interception or finish() -> Activity task-stack pop). The raw-key onKeyUp
    // back-tracking doesn't carry through a4l's direct dispatch, so route it
    // here on the press and consume both edges rather than dispatching BACK as
    // a plain KeyEvent.
    if (keycode == 4) {
      if (key_down)
        present_back(env);
      return;
    }
    if (key_down) {
      // Shift+Arrow/Home/End -> extend the selection through the
      // InputConnection (the host key path can't; see
      // present_try_extend_selection). Any other real key ends the selection
      // run.
      const bool shift_held = (s->meta_state & 0x1) != 0;
      const bool is_sel_move =
          keycode == 21 || keycode == 22 || keycode == 122 || keycode == 123;
      if (shift_held && is_sel_move &&
          present_try_extend_selection(s, env, keycode)) {
        present_sync_ime_focus(s);
        return;
      }
      if (acl_modifier_meta_bits(k->keycode, k->keysym) == 0)
        s->sel_anchor = -1;  // non-modifier key ends the run
      // A printable char with no Ctrl/Alt held -> commit to the editor (Shift
      // is already folded into the keysym as the upper-case codepoint). With
      // Ctrl/Alt down it's a shortcut, not text.
      if ((s->meta_state & (0x1000 | 0x2)) == 0) {
        if (std::uint32_t cp = keysym_to_codepoint(k->keysym); cp != 0) {
          present_deliver_input(s, wm::TextInput{utf8_encode(cp), false, 1});
          return;
        }
      }
      // Backspace / forward-delete with NO selection edit the focused editor's
      // InputConnection (the buffer typing fills) — a raw KEYCODE_DEL to the
      // hollow decor view does not reliably reach a Compose TextField. With a
      // selection the helper deletes it. Only when no editor is focused do we
      // fall through to KeyEvent dispatch (a game/shortcut that wants the raw
      // key).
      if (keycode == 67 && present_try_delete_surrounding(s, env, 1, 0))
        return;  // KEYCODE_DEL
      if (keycode == 112 && present_try_delete_surrounding(s, env, 0, 1))
        return;  // KEYCODE_FORWARD_DEL
    }
    if (s->keyevent_cls == nullptr || s->dispatch_key == nullptr)
      return;
    const jint action = key_down ? 0 : 1;
    // A key's down time is its own, not the last touch's.
    const std::int64_t key_time = input_now_ms();
    if (key_down)
      s->key_down_time = key_time;
    // Build with the full ctor so metaState rides along (Shift+Arrow
    // selection). Fall back to the 2-arg ctor if the 6-arg id didn't resolve.
    jobject ke = s->ke_obtain_meta != nullptr
                     ? env->NewObject(s->keyevent_cls, s->ke_obtain_meta,
                                      static_cast<jlong>(s->key_down_time),
                                      static_cast<jlong>(key_time), action,
                                      keycode, 0, s->meta_state)
                     : (s->ke_obtain != nullptr
                            ? env->NewObject(s->keyevent_cls, s->ke_obtain,
                                             action, keycode)
                            : nullptr);
    jboolean kh = JNI_FALSE;
    if (ke != nullptr) {
      // The method looked up on the window's own class: a focusable
      // PopupWindow's root is no DecorView, which s->dispatch_key is from.
      // Android leaves touch mode at a key that moves the focus or types,
      // before the key is dispatched. A jar that predates the method has none.
      if (s->hostbootstrap_cls != nullptr) {
        static jmethodID key_touch_mode = nullptr;
        static bool looked = false;
        if (!looked) {
          looked = true;
          key_touch_mode =
              env->GetStaticMethodID(s->hostbootstrap_cls, "keyTouchMode",
                                     "(Landroid/view/KeyEvent;)V");
          if (env->ExceptionCheck() == JNI_TRUE)
            env->ExceptionClear();
        }
        if (key_touch_mode != nullptr) {
          env->CallStaticVoidMethod(s->hostbootstrap_cls, key_touch_mode, ke);
          if (env->ExceptionCheck() == JNI_TRUE)
            env->ExceptionClear();
        }
      }
      const KeyWindow root(s, env);
      jclass rc = env->GetObjectClass(root.view);
      jmethodID dispatch = rc != nullptr
                               ? env->GetMethodID(rc, "dispatchKeyEvent",
                                                  "(Landroid/view/KeyEvent;)Z")
                               : nullptr;
      if (dispatch != nullptr)
        kh = env->CallBooleanMethod(root.view, dispatch, ke);
      if (rc != nullptr)
        env->DeleteLocalRef(rc);
      env->DeleteLocalRef(ke);
    }
    static int kdiag = 0;
    if (kdiag < 24) {
      // A key that types text is logged without its codes: they say what was
      // typed, and the first keys an app gets are often a sign-in's.
      if (input::keysym_types_text(k->keysym))
        log::i(kTag,
               "input: key action={} (a key that types text) meta={:#x} "
               "full_ctor={} ke={} handled={}",
               action, s->meta_state, s->ke_obtain_meta != nullptr,
               ke != nullptr, kh == JNI_TRUE);
      else
        log::i(kTag,
               "input: key action={} evdev={} keysym={:#x} android={} "
               "meta={:#x} full_ctor={} ke={} handled={}",
               action, k->keycode, k->keysym, keycode, s->meta_state,
               s->ke_obtain_meta != nullptr, ke != nullptr, kh == JNI_TRUE);
      ++kdiag;
    }
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    present_sync_ime_focus(
        s);  // a key (e.g. Tab) that moved focus onto/off a text field
  } else if (const auto* t = std::get_if<wm::TextInput>(&ev)) {
    // IME text from the compositor: route to the focused view's
    // InputConnection. preedit -> setComposingText (in-progress), a final
    // commit -> commitText. The focused editor is resolved per event
    // (findFocus, then onCreateInputConnection) so it tracks focus changes; a
    // Compose AndroidComposeView returns the connection for its active
    // TextField.
    // Its length only: the text is what was typed, a password among it.
    log::i(kTag, "IME {}: {} bytes", t->preedit ? "preedit" : "committed",
           t->text.size());
    const KeyWindow root(s, env);
    jclass vcls = env->GetObjectClass(root.view);
    jmethodID find_focus =
        vcls ? env->GetMethodID(vcls, "findFocus", "()Landroid/view/View;")
             : nullptr;
    jobject focused =
        find_focus ? env->CallObjectMethod(root.view, find_focus) : nullptr;
    jobject target = focused != nullptr ? focused : root.view;
    jclass fcls = env->GetObjectClass(target);
    jmethodID create_ic =
        fcls ? env->GetMethodID(
                   fcls, "onCreateInputConnection",
                   "(Landroid/view/inputmethod/EditorInfo;)Landroid/view/"
                   "inputmethod/InputConnection;")
             : nullptr;
    jclass ei_cls = env->FindClass("android/view/inputmethod/EditorInfo");
    jmethodID ei_ctor =
        ei_cls ? env->GetMethodID(ei_cls, "<init>", "()V") : nullptr;
    jobject ei = ei_ctor ? env->NewObject(ei_cls, ei_ctor) : nullptr;
    jobject ic = (create_ic != nullptr && ei != nullptr)
                     ? env->CallObjectMethod(target, create_ic, ei)
                     : nullptr;
    if (ic != nullptr) {
      jclass ic_cls = env->GetObjectClass(ic);
      jmethodID m =
          ic_cls ? env->GetMethodID(
                       ic_cls, t->preedit ? "setComposingText" : "commitText",
                       "(Ljava/lang/CharSequence;I)Z")
                 : nullptr;
      jstring str = env->NewStringUTF(t->text.c_str());
      if (m != nullptr)
        env->CallBooleanMethod(ic, m, str, static_cast<jint>(t->cursor));
      if (str != nullptr)
        env->DeleteLocalRef(str);
      if (ic_cls != nullptr)
        env->DeleteLocalRef(ic_cls);
      env->DeleteLocalRef(ic);
    }
    if (ei != nullptr)
      env->DeleteLocalRef(ei);
    if (ei_cls != nullptr)
      env->DeleteLocalRef(ei_cls);
    if (fcls != nullptr)
      env->DeleteLocalRef(fcls);
    if (focused != nullptr)
      env->DeleteLocalRef(focused);
    if (vcls != nullptr)
      env->DeleteLocalRef(vcls);
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
  } else if (const auto* d = std::get_if<wm::DeleteSurroundingText>(&ev)) {
    log::i(kTag, "IME delete-surrounding: before={} after={}", d->before,
           d->after);
    present_try_delete_surrounding(s, env, static_cast<jint>(d->before),
                                   static_cast<jint>(d->after));
  }
}

// When a touch event was, on present_now_ns()'s clock: the compositor's time
// for it where that is a time shortly ago on the same clock, and otherwise now.
// Never before the event that came before it.
std::int64_t touch_time_ns(PresentSession* s, const wm::PointerInput& p) {
  constexpr std::int64_t kMs = 1000000;
  constexpr std::int32_t kOldest = 2000;
  const auto now = static_cast<std::int64_t>(present_now_ns());
  std::int64_t at = now;
  if (p.time_ms != 0) {
    const auto ago = static_cast<std::int32_t>(
        static_cast<std::uint32_t>(now / kMs) - p.time_ms);
    if (ago >= 0 && ago <= kOldest)
      at = (now / kMs - ago) * kMs;
  }
  s->touch_ns = std::max(s->touch_ns, at);
  return s->touch_ns;
}

// An event of the compositor's. A finger's move waits for the frame; whatever
// else comes, the moves before it go first.
void present_take_input(PresentSession* s, const wm::InputEvent& ev) {
  const auto hand_on = [s](const std::vector<wm::TouchResampler::Sample>& all) {
    for (const auto& m : all)
      present_deliver_input(s, wm::InputEvent{m.at}, m.time_ns);
  };
  const auto* p = std::get_if<wm::PointerInput>(&ev);
  if (p == nullptr || p->count == 0) {
    hand_on(s->touch_moves.flush());
    present_deliver_input(s, ev);
    return;
  }
  const std::int64_t at = touch_time_ns(s, *p);
  if (p->action == wm::PointerInput::Action::Move && s->touch_by_frame) {
    if (s->touch_moves.full())
      hand_on(s->touch_moves.flush());
    s->touch_moves.add(*p, at);
    return;
  }
  hand_on(s->touch_moves.flush());
  wm::PointerInput last = *p;
  s->touch_moves.pass(last, at);
  present_deliver_input(s, wm::InputEvent{last}, at);
}

void take_first_size(JNIEnv* env, PresentSession* s);

jlong JNICALL PresentDriver_nOpen(JNIEnv* env,
                                  jclass,
                                  jobject view,
                                  jint w,
                                  jint h,
                                  jstring title,
                                  jstring appId) {
  if (!wm::wayland_available()) {
    log::i(kTag, "PresentDriver.nOpen: no Wayland compositor reachable");
    return 0;
  }
  auto begin = reinterpret_cast<long (*)(int, int)>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_gpu_begin_frame"));
  auto finish = reinterpret_cast<bool (*)(int, PresentDmabuf*)>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_gpu_end_frame"));
  if (begin == nullptr || finish == nullptr) {
    log::w(kTag,
           "PresentDriver.nOpen: GPU begin/end frame missing "
           "(libacl_graphics_jni?)");
    return 0;
  }
  auto* s = new PresentSession();
  if (const char* e = std::getenv("ACL_BACK_GESTURE");
      e != nullptr && *e == '0')
    s->back_gesture_on = false;
  env->GetJavaVM(&s->vm);
  s->w = w;
  s->h = h;
  const jint ms_exactly = 1 << 30;  // MeasureSpec.EXACTLY
  const jint ms_mask = 0x3 << 30;
  s->wspec = (w & ~ms_mask) | ms_exactly;
  s->hspec = (h & ~ms_mask) | ms_exactly;
  s->gpu_begin = begin;
  s->gpu_end = finish;
  s->deliver_vsync = reinterpret_cast<void (*)(JNIEnv*, jlong)>(
      ::dlsym(RTLD_DEFAULT, "acl_deliver_vsync"));
  s->vsync_pending =
      reinterpret_cast<int (*)()>(::dlsym(RTLD_DEFAULT, "acl_vsync_pending"));
  s->vsync_set_immediate = reinterpret_cast<void (*)(int)>(
      ::dlsym(RTLD_DEFAULT, "acl_vsync_set_immediate"));
  s->view = env->NewGlobalRef(view);

  // Resolve the View traversal methods + input dispatch entry points.
  if (jclass vc = env->GetObjectClass(view)) {
    s->m_measure = env->GetMethodID(vc, "measure", "(II)V");
    s->m_gmw = env->GetMethodID(vc, "getMeasuredWidth", "()I");
    s->m_gmh = env->GetMethodID(vc, "getMeasuredHeight", "()I");
    s->m_layout = env->GetMethodID(vc, "layout", "(IIII)V");
    s->m_draw = env->GetMethodID(vc, "draw", "(Landroid/graphics/Canvas;)V");
    s->m_layout_requested = env->GetMethodID(vc, "isLayoutRequested", "()Z");
    s->dispatch_touch = env->GetMethodID(vc, "dispatchTouchEvent",
                                         "(Landroid/view/MotionEvent;)Z");
    s->dispatch_key =
        env->GetMethodID(vc, "dispatchKeyEvent", "(Landroid/view/KeyEvent;)Z");
    env->DeleteLocalRef(vc);
  }
  // Overlay input routing (Dialog/PopupWindow gets input first). Best-effort —
  // absent it, input falls through to the Activity as before.
  if (jclass hb = env->FindClass("org/acl/internal/HostBootstrap")) {
    s->hostbootstrap_cls = static_cast<jclass>(env->NewGlobalRef(hb));
    s->m_tree_observer = env->GetStaticMethodID(hb, "dispatchTreeObserver",
                                                "(Landroid/view/View;Z)Z");
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    s->m_layout_underlays =
        env->GetStaticMethodID(hb, "layoutUnderlays", "(II)Z");
    s->m_layout_begins =
        env->GetStaticMethodID(hb, "layoutBegins", "(Landroid/view/View;)V");
    s->m_layout_ends =
        env->GetStaticMethodID(hb, "layoutEnds", "(Landroid/view/View;)V");
    s->m_draw_underlays = env->GetStaticMethodID(
        hb, "drawUnderlays", "(Landroid/graphics/Canvas;)V");
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    s->route_overlay_touch = env->GetStaticMethodID(
        hb, "routeOverlayTouch", "(Landroid/view/MotionEvent;)Z");
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    s->key_window =
        env->GetStaticMethodID(hb, "keyWindow", "()Landroid/view/View;");
    env->DeleteLocalRef(hb);
  }
  if (env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();
  if (jclass mecls = env->FindClass("android/view/MotionEvent")) {
    s->me_obtain = env->GetStaticMethodID(mecls, "obtain",
                                          "(JJIFFI)Landroid/view/MotionEvent;");
    s->me_recycle = env->GetMethodID(mecls, "recycle", "()V");
    s->me_set_source = env->GetMethodID(mecls, "setSource", "(I)V");
    if (env->ExceptionCheck() == JNI_TRUE) {
      env->ExceptionClear();
      s->me_set_source = nullptr;
    }
    s->motionevent_cls = static_cast<jclass>(env->NewGlobalRef(mecls));
    env->DeleteLocalRef(mecls);
  } else {
    env->ExceptionClear();
  }
  if (jclass kecls = env->FindClass("android/view/KeyEvent")) {
    s->ke_obtain = env->GetMethodID(kecls, "<init>", "(II)V");
    s->ke_obtain_meta = env->GetMethodID(
        kecls, "<init>", "(JJIIII)V");  // +metaState (Shift+Arrow select)
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    s->keyevent_cls = static_cast<jclass>(env->NewGlobalRef(kecls));
    env->DeleteLocalRef(kecls);
  } else {
    env->ExceptionClear();
  }
  if (env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();

  auto to_utf8 = [&](jstring js) -> std::string {
    if (js == nullptr)
      return {};
    const char* c = env->GetStringUTFChars(js, nullptr);
    std::string out(c != nullptr ? c : "");
    if (c != nullptr)
      env->ReleaseStringUTFChars(js, c);
    return out;
  };
  const std::string t = to_utf8(title);
  std::string a = to_utf8(appId);
  // ACL_APP_ID overrides the xdg_toplevel app_id — diagnostic for whether
  // gnome-shell gates its OSK on the focused window being a tracked application
  // (a real .desktop app_id) vs a4l's package.
  if (const char* e = std::getenv("ACL_APP_ID"); e != nullptr && *e != '\0')
    a = e;

  const wm::InputCallback input = [s](const wm::InputEvent& ev) {
    present_take_input(s, ev);
  };
  // A GL session made in place by native eglGetDisplay during onCreate (a
  // WebView's GL init does this, not only a Flutter engine's) has a window of
  // its own, and on this path nothing will adopt it. Under ivi-shell that
  // window holds the configured surface id, and the compositor refuses the
  // same id for the window opened here: the app exited at once. Its EGL
  // display stays in use, so only the id is given up.
  {
    std::lock_guard<std::mutex> lk(g_pending_gl_mtx);
    if (g_pending_gl_session != nullptr &&
        g_pending_gl_session->presenter != nullptr)
      g_pending_gl_session->presenter->release_shell_id();
  }
  s->presenter = wm::presenter_open(w, h, t.empty() ? "acl" : t,
                                    a.empty() ? "org.acl.app" : a, input,
                                    /*want_ime=*/true);
  if (!s->presenter) {
    log::w(kTag, "PresentDriver.nOpen: presenter_open failed");
    if (s->view != nullptr)
      env->DeleteGlobalRef(s->view);
    if (s->motionevent_cls != nullptr)
      env->DeleteGlobalRef(s->motionevent_cls);
    if (s->keyevent_cls != nullptr)
      env->DeleteGlobalRef(s->keyevent_cls);
    delete s;
    return 0;
  }
  // Publish this as the app's active presenter so decoded video frames can be
  // routed to its HW plane (wm::SubsurfacePlane) via present_video from the
  // media/decode side.
  wm::add_video_presenter(s->presenter.get());
  // Deferred present (UI-thread/RenderThread split) is the DEFAULT: the
  // present-root records into an SkPicture replayed on a dedicated RenderThread
  // that owns all GrContext work, so the UI thread does none (GrDirectContext
  // is single-threaded). This path is required for the WebView draw functor
  // (its on_sync/CommitFrameOnRT frame-pull has no home on the immediate path)
  // and was validated clean across the 19-app F-Droid corpus (16 render, 2
  // libGDX on the GL path, 0 regressions). Opt out with ACL_PRESENT_IMMEDIATE
  // to get the old immediate path (the UI thread wraps the persistent GPU
  // SkCanvas here — begin_frame clears it each tick, same handle — and the
  // present-root RecordingCanvas draws straight onto it). ACL_PRESENT_RT is
  // still honored for back-compat (it now just re-selects the default).
  // The render targets take a modifier the compositor advertises. One that
  // lists only LINEAR (an embedded shell) refuses the GPU's tiled choice, and
  // so does the --split broker on its behalf. An older graphics library has
  // no such entry point and keeps its own choice.
  if (auto set_mods =
          reinterpret_cast<void (*)(const std::uint64_t*, std::size_t)>(
              ::dlsym(RTLD_DEFAULT, "acl_graphics_gpu_set_modifiers"))) {
    const std::vector<std::uint64_t>& mods = s->presenter->modifiers();
    set_mods(mods.data(), mods.size());
  }
  // ACL_PRESENT_SWAPCHAIN: hand the graphics library the toplevel so that it
  // presents through a Vulkan swapchain where the driver has
  // VK_KHR_wayland_surface. The driver's WSI then allocates the window's
  // buffers and commits them, over whatever protocol the vendor's stack
  // uses for that. On an SA8155P board the compositor then scans the buffers
  // out directly; the driver does not compress them (ACL_PRESENT_EGL). Not
  // under --split: the surface belongs to the broker. Not with
  // ACL_PRESENT_LINEAR_ONLY either: that asks for a4l's own LINEAR dma-bufs,
  // and a swapchain's modifier is the driver's to choose.
  if (std::getenv("ACL_PRESENT_SWAPCHAIN") != nullptr &&
      std::getenv("ACL_PRESENT_LINEAR_ONLY") == nullptr &&
      !wm::split_child_active()) {
    if (auto set_surface = reinterpret_cast<bool (*)(void*, void*)>(
            ::dlsym(RTLD_DEFAULT, "acl_graphics_gpu_set_wayland_surface"))) {
      void* const dpy = s->presenter->gl_display();
      void* const surf = s->presenter->gl_surface();
      s->swapchain_asked =
          dpy != nullptr && surf != nullptr && set_surface(dpy, surf);
      log::i(kTag, "present: swapchain on the toplevel {}",
             s->swapchain_asked ? "requested" : "not available");
    }
  }
  // ACL_PRESENT_EGL: present each rendered dma-buf through an EGL window on
  // the toplevel (gfx/egl_blit.h), for a vendor stack whose EGL gives window
  // buffers what neither linux-dmabuf nor its Vulkan swapchain does (on an
  // SA8155P board, hardware compression). One more GPU pass per frame. The
  // swapchain wins where both are asked for, --split has no surface here, and
  // ACL_PRESENT_LINEAR_ONLY asks for a4l's own dma-bufs at the compositor.
  // Without any of these variables the library is still offered the toplevel:
  // it keeps presenting dma-bufs, and takes a swapchain only on a driver that
  // does not list dma-buf for the images it exports (VeriSilicon's 6.4.11,
  // whose exported buffers a compositor shows scrambled). An older library
  // has no such entry point.
  if (!s->swapchain_asked && std::getenv("ACL_PRESENT_SWAPCHAIN") == nullptr &&
      std::getenv("ACL_PRESENT_EGL") == nullptr &&
      std::getenv("ACL_PRESENT_LINEAR_ONLY") == nullptr &&
      !wm::split_child_active()) {
    if (auto offer = reinterpret_cast<bool (*)(void*, void*)>(
            ::dlsym(RTLD_DEFAULT, "acl_graphics_gpu_offer_wayland_surface"))) {
      void* const dpy = s->presenter->gl_display();
      void* const surf = s->presenter->gl_surface();
      s->swapchain_offered =
          dpy != nullptr && surf != nullptr && offer(dpy, surf);
    }
  }
  if (std::getenv("ACL_PRESENT_EGL") != nullptr && !s->swapchain_asked &&
      std::getenv("ACL_PRESENT_LINEAR_ONLY") == nullptr &&
      !wm::split_child_active()) {
#if ACL_HAVE_GL
    s->egl_window_asked = s->presenter->gl_display() != nullptr &&
                          s->presenter->gl_surface() != nullptr;
#endif
    log::i(kTag, "present: EGL window on the toplevel {}",
           s->egl_window_asked ? "requested" : "not available");
  }
  // ACL_PRESENT_ALLOW_ABGR: also offer the other byte order, for a GPU whose
  // tiled modifier exists only there (Adreno 640: a vendor modifier for
  // ABGR8888, LINEAR alone for ARGB8888). Opt-in, because advertising such a
  // modifier does not mean the compositor shows it: on an SA8155P board
  // Weston 8 took the buffer and the panel showed it scrambled. A
  // presenter that does not report per-format lists (--split) gives none, and
  // ACL_PRESENT_LINEAR_ONLY wins over this.
  if (std::getenv("ACL_PRESENT_ALLOW_ABGR") != nullptr &&
      std::getenv("ACL_PRESENT_LINEAR_ONLY") == nullptr) {
    if (auto set_fmt_mods = reinterpret_cast<void (*)(
            std::uint32_t, const std::uint64_t*, std::size_t)>(
            ::dlsym(RTLD_DEFAULT, "acl_graphics_gpu_set_format_modifiers"))) {
      constexpr std::uint32_t kDrmFormatAbgr8888 = 0x34324241u;  // 'AB24'
      const std::vector<std::uint64_t> mods =
          s->presenter->modifiers_for(kDrmFormatAbgr8888);
      set_fmt_mods(kDrmFormatAbgr8888, mods.data(), mods.size());
    }
  }
  s->deferred = std::getenv("ACL_PRESENT_IMMEDIATE") == nullptr;
  const jlong ch =
      s->deferred
          ? 1
          : s->gpu_begin(w, h);  // deferred: device inits on the RT's 1st frame
  if (ch != 0) {
    if (s->deferred) {
      // Enable deferral BEFORE the present-root beginRecording below so its
      // RecordingCanvas records.
      if (auto set_defer = reinterpret_cast<void (*)(int)>(
              ::dlsym(RTLD_DEFAULT, "acl_graphics_set_present_defer")))
        set_defer(1);
      s->rthread = std::make_unique<RenderThread>();
      s->rthread->start(s);
      log::i(kTag,
             "PresentDriver.nOpen: deferred present + RenderThread enabled "
             "(ACL_PRESENT_RT)");
    } else if (auto set_present = reinterpret_cast<void (*)(jlong)>(
                   ::dlsym(RTLD_DEFAULT, "acl_graphics_set_present_canvas"))) {
      // Compose paints via Canvas.drawRenderNode, which requires an
      // isHardwareAccelerated() RecordingCanvas — a plain Canvas throws. So
      // back the frame with a "present-root" RenderNode: graphics_jni maps that
      // node's RecordingCanvas onto the GPU SkCanvas (ch), so its draws land
      // immediately AND Compose's RenderNode layers replay through it.
      set_present(ch);
    }
    // Register a4l's bionic-%fs RunScope wrappers for the WebView AwDrawFn
    // Vulkan functor into graphics_jni (webview_functor.cpp), so its SkDrawable
    // can drive Chromium's init_vk/draw_vk/ post_draw_vk. Once per process;
    // graphics_jni is loaded by here.
    if (static bool wv_hooked = false; !wv_hooked) {
      if (auto set_hooks = reinterpret_cast<void (*)(
              void (*)(int, void*), void (*)(int, void*), void (*)(int, void*),
              void (*)(int, void*))>(
              ::dlsym(RTLD_DEFAULT, "acl_graphics_set_webview_vk_hooks"))) {
        set_hooks(&acl_webview_functor_vk_sync, &acl_webview_functor_vk_init,
                  &acl_webview_functor_vk_draw,
                  &acl_webview_functor_vk_post_draw);
        wv_hooked = true;
      }
    }
    // A deferred present's root canvas and node are made once, and every window
    // after the first draws into the same. The graphics natives keep the one
    // recorder they made for the root, and a canvas the last window had would
    // free it when it is collected: an app in the background opens a window
    // each time it is asked for one. Only touched here, on the main thread.
    static jobject root_canvas = nullptr, root_node = nullptr;
    bool recording = false;
    if (s->deferred && root_canvas != nullptr) {
      s->canvas = env->NewGlobalRef(root_canvas);
      s->root_node = env->NewGlobalRef(root_node);
      recording = true;
    } else if (jclass rnC = env->FindClass("android/graphics/RenderNode")) {
      jmethodID rnCtor =
          env->GetMethodID(rnC, "<init>", "(Ljava/lang/String;)V");
      jmethodID beginRec = env->GetMethodID(
          rnC, "beginRecording", "(II)Landroid/graphics/RecordingCanvas;");
      if (rnCtor != nullptr && beginRec != nullptr) {
        jstring nm = env->NewStringUTF("acl$present$root");
        jobject node = env->NewObject(rnC, rnCtor, nm);
        env->DeleteLocalRef(nm);
        if (env->ExceptionCheck() == JNI_TRUE) {
          env->ExceptionDescribe();
          env->ExceptionClear();
        }
        if (node != nullptr && env->ExceptionCheck() == JNI_FALSE) {
          // The root's canvas is made new, not taken with beginRecording:
          // that hands out a pooled RecordingCanvas when the app has already
          // recorded a RenderNode, and a pooled one is reset in place, so the
          // graphics natives never see the root's canvas being created and
          // the frame they present stays empty.
          jobject c = nullptr;
          if (jclass rcC = env->FindClass("android/graphics/RecordingCanvas")) {
            if (jmethodID rcCtor = env->GetMethodID(
                    rcC, "<init>", "(Landroid/graphics/RenderNode;II)V"))
              c = env->NewObject(rcC, rcCtor, node, w, h);
            env->DeleteLocalRef(rcC);
          }
          if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionClear();
            c = nullptr;
          }
          if (c == nullptr)
            c = env->CallObjectMethod(node, beginRec, w, h);
          if (c != nullptr && env->ExceptionCheck() == JNI_FALSE) {
            s->canvas = env->NewGlobalRef(c);
            s->root_node = env->NewGlobalRef(node);
            if (s->deferred) {
              root_canvas = env->NewGlobalRef(c);
              root_node = env->NewGlobalRef(node);
            }
            recording = true;
            env->DeleteLocalRef(c);
          }
          env->DeleteLocalRef(node);
        }
      }
      env->DeleteLocalRef(rnC);
    }
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    // Fallback: no RecordingCanvas (older/odd framework) — a plain Canvas still
    // renders classic Views.
    if (!recording) {
      if (jclass canvasC = env->FindClass("android/graphics/Canvas")) {
        if (jmethodID cctor = env->GetMethodID(canvasC, "<init>", "(J)V")) {
          jobject c = env->NewObject(canvasC, cctor, ch);
          if (c != nullptr) {
            s->canvas = env->NewGlobalRef(c);
            env->DeleteLocalRef(c);
          }
        }
        env->DeleteLocalRef(canvasC);
      }
      log::w(kTag,
             "PresentDriver.nOpen: RecordingCanvas unavailable; Compose layers "
             "will not replay");
    }
  }
  if (env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();
  // Skia present: no GLSurfaceView on the toplevel, so a TextureView's GLThread
  // need not wait for a wayland GL session in get_display — wake it now so it
  // takes the gbm fallback immediately.
  {
    std::lock_guard<std::mutex> lk(g_gl_session.mtx);
    g_gl_session.no_gl_session = true;
  }
  g_gl_session.cv.notify_all();
  log::i(kTag, "PresentDriver.nOpen: {}x{} presenter ready (looper-driven)", w,
         h);
  take_first_size(env, s);
  return reinterpret_cast<jlong>(s);
}

jint JNICALL PresentDriver_nFd(JNIEnv*, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  return (s != nullptr && s->presenter) ? s->presenter->fd() : -1;
}
// IME show/hide from HostBootstrap's InputMethodManager interception (a focused
// text field). Runs on the looper/present thread (approach A), so it can drive
// the presenter's text-input directly.
void JNICALL PresentDriver_nSetImeVisible(JNIEnv*,
                                          jclass,
                                          jlong sp,
                                          jboolean visible) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s != nullptr && s->presenter)
    ask_ime(s, visible == JNI_TRUE);
}
// The keyboard once more, while it is wanted (IPresenter::ask_ime_again). Same
// thread.
void JNICALL PresentDriver_nAskImeAgain(JNIEnv*,
                                        jclass,
                                        jlong sp,
                                        jboolean no_answer) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s != nullptr && s->presenter && s->ime_asked)
    s->presenter->ask_ime_again(no_answer == JNI_TRUE);
}
// The inputType of the field that takes text. Same thread.
void JNICALL PresentDriver_nSetImeType(JNIEnv*, jclass, jlong sp, jint type) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s != nullptr && s->presenter)
    s->presenter->set_ime_type(static_cast<std::uint32_t>(type));
}
// Put UTF-8 text on the host clipboard (wl_data_device.set_selection). Called
// from HostBootstrap when a Share / ClipboardManager copy is routed to the
// host. Runs on the present/main thread.
void JNICALL PresentDriver_nSetClipboard(JNIEnv* env,
                                         jclass,
                                         jlong sp,
                                         jstring text) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s == nullptr || !s->presenter || text == nullptr)
    return;
  const char* c = env->GetStringUTFChars(text, nullptr);
  if (c != nullptr) {
    s->presenter->set_clipboard(std::string(c));
    env->ReleaseStringUTFChars(text, c);
  }
}
// Swap the presented decor to a newly-launched Activity's (splash -> Main). The
// present loop traverses s->view every frame; replace that global ref and the
// next frame draws the new decor. The traversal method IDs
// (measure/layout/draw/dispatch*) are declared on android.view.View, so they
// stay valid for any decor and need not be re-resolved. Runs on the
// present/main thread (an internal startActivity is dispatched there), so no
// cross-thread hazard with nTraverse. Force-record pulse: a countdown of frames
// over which the whole view tree is re-recorded (every RenderNode's nIsValid ->
// false) rather than replayed from cache. Set by nPulseForceRecord on an
// activity transition (a pop/restore brings back a fully laid-out decor whose
// content RenderNodes still hold the display lists from before it was
// backgrounded; a4l's default cache path never re- traverses them, so the
// content draws stale/empty until it is force-recorded once). A short pulse
// refreshes the tree at the transition and then returns to the cheap cache
// path. Cross-thread: set on the main thread (restoreDecor), read/decremented
// on the present thread (nTraverse).
static std::atomic<int> g_force_record_pulse{0};
void JNICALL PresentDriver_nSetContentView(JNIEnv* env,
                                           jclass,
                                           jlong sp,
                                           jobject view,
                                           jboolean keep_plane) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s == nullptr || view == nullptr)
    return;
  jobject old = s->view;
  s->view = env->NewGlobalRef(view);
  s->global_layout_due = true;
  if (old != nullptr)
    env->DeleteGlobalRef(old);
  // The old screen's video SurfaceView (if any) is gone — hide the stale video
  // plane and restore a full opaque region so the new screen isn't left with a
  // video hole. A new screen's video re-arms via maybeInjectVideoSurface. The
  // plane stays when its Activity is still on screen, under a translucent one
  // or after it (HostBootstrap.dropHiddenPlanes).
  if (s->presenter && keep_plane == JNI_FALSE)
    s->presenter->reset_video_overlay();
  log::i(kTag,
         "PresentDriver.nSetContentView: decor swapped (activity transition)");
}
// Force the whole view tree to re-record for the next `frames` traversals.
// Called on an activity transition (restoreDecor) so a restored decor's stale
// content RenderNodes refresh instead of replaying pre-background display lists
// (which draw blank, letting the previous screen bleed through — a "page
// overlay"). A latch (max, not overwrite) so overlapping transitions coalesce.
void JNICALL PresentDriver_nPulseForceRecord(JNIEnv*,
                                             jclass,
                                             jlong,
                                             jint frames) {
  if (frames < 0)
    frames = 0;
  int cur = g_force_record_pulse.load(std::memory_order_relaxed);
  if (frames > cur)
    g_force_record_pulse.store(frames, std::memory_order_relaxed);
}
jint JNICALL PresentDriver_nRepeatFd(JNIEnv*, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  return (s != nullptr && s->presenter) ? s->presenter->repeat_fd() : -1;
}
// The compositor resized a GL app's window. The app renders the toplevel
// itself, so it has to be told: the wl_egl_window takes the new size (Mesa
// allocates at it from the next swap), the SurfaceView's holder reports it
// (a GLSurfaceView's renderer gets onSurfaceChanged; Flutter's engine resizes
// its onscreen surface), and the decor is laid out at it (hit-testing, and
// Flutter's viewport metrics). Main thread.
//
// A --split child's window is a gbm surface, which cannot change size in
// place, and the app's render thread has it current. It is left as it is:
// the holder's surfaceChanged makes the app build a new window surface
// (GLSurfaceView and Flutter both do), and that one is made at the new size.
// Until then the app's frames are the old size, which the broker still takes.
void gl_session_resize(JNIEnv* env, PresentSession* s, int w, int h) {
  {
    std::lock_guard<std::mutex> lk(g_gl_session.mtx);
    g_gl_session.w = w;
    g_gl_session.h = h;
    if (g_gl_session.window && !g_gl_session.split)
      g_gl_session.window->resize(w, h, nullptr);
  }
  s->w = w;
  s->h = h;
  if (s->hostbootstrap_cls != nullptr) {
    if (jmethodID m =
            env->GetStaticMethodID(s->hostbootstrap_cls, "resizeGlSurface",
                                   "(Landroid/view/View;II)V"))
      env->CallStaticVoidMethod(s->hostbootstrap_cls, m, s->view, w, h);
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
  }
  if (s->m_measure != nullptr && s->m_layout != nullptr) {
    const jint mask = 0x3 << 30;  // MeasureSpec.EXACTLY(size)
    env->CallVoidMethod(s->view, s->m_measure, (w & ~mask) | (1 << 30),
                        (h & ~mask) | (1 << 30));
    env->CallVoidMethod(s->view, s->m_layout, 0, 0, w, h);
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
  }
  log::i(kTag, "GL session: resized to {}x{}", w, h);
}

// Tells the app its window's size. `keyboard`: a window that only got lower
// has the on-screen keyboard under it, which changes no configuration.
void tell_window_size(JNIEnv* env, PresentSession* s, bool keyboard) {
  s->keyboard_size = false;
  if (s->hostbootstrap_cls != nullptr) {
    if (jmethodID m = env->GetStaticMethodID(
            s->hostbootstrap_cls, "resizeWindow", "(Landroid/view/View;IIZ)Z"))
      s->keyboard_size = env->CallStaticBooleanMethod(
                             s->hostbootstrap_cls, m, s->view, s->w, s->h,
                             static_cast<jboolean>(keyboard)) == JNI_TRUE;
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
  }
  // AConfiguration in native code follows, as the Java Configuration does.
  if (!s->keyboard_size && s->w > 0 && s->h > 0)
    acl::ndk::set_display_config(s->w, s->h, 0);
}

// The compositor resized a View-tree app's window. The session takes the size
// (the measure specs, the picture's bounds, and through the RenderThread's next
// job the GPU render target and its dma-bufs), and the app is told the way
// Android tells it: a configuration change (HostBootstrap.resizeWindow). Main
// thread. Deferred present only: the immediate path's Canvas wraps the one
// SkCanvas the render target had when the session opened.
void view_session_resize(JNIEnv* env, PresentSession* s, int w, int h) {
  // A new density is told with the size, changed or not: at another scale the
  // same pixels are another size in dp.
  if (!s->deferred || (w == s->w && h == s->h && !s->density_changed))
    return;
  s->density_changed = false;
  s->w = w;
  s->h = h;
  const jint ms_exactly = 1 << 30;  // MeasureSpec.EXACTLY
  const jint ms_mask = 0x3 << 30;
  s->wspec = (w & ~ms_mask) | ms_exactly;
  s->hspec = (h & ~ms_mask) | ms_exactly;
  tell_window_size(env, s, ime_up(s));
  // Draw the next frames whatever the idle gate thinks: nothing the app drew
  // may have changed, and the window has.
  if (g_force_record_pulse.load(std::memory_order_relaxed) < 3)
    g_force_record_pulse.store(3, std::memory_order_relaxed);
  log::i(kTag, "View session: resized to {}x{}", w, h);
}

// The compositor wants the window drawn at another scale: it was moved to an
// output of another scale, or the output's scale was changed. The presenter
// draws at it already (take_scale). The app is given the density of the new
// scale, as it was given the first at start; the resize that follows tells it
// (HostBootstrap.resizeWindow builds the Configuration again). ACL_DENSITY_DPI
// still sets the density over the output's.
void take_display_scale(JNIEnv* env, PresentSession* s) {
  int scale = 0;
  if (!s->presenter->take_scale(&scale))
    return;
  svc::window().set_display(0, 0, scale);
  wm::set_display_scale(scale);
  const int dpi = acl_density_dpi();
  log::i(kTag, "display scale now {:.2f} ({} dpi)", scale / 120.0, dpi);
  if (s->hostbootstrap_cls != nullptr) {
    if (jmethodID m = env->GetStaticMethodID(s->hostbootstrap_cls, "setDisplay",
                                             "(III)V"))
      env->CallStaticVoidMethod(s->hostbootstrap_cls, m, 0, 0,
                                static_cast<jint>(dpi));
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
  }
  acl::ndk::set_display_config(0, 0, dpi);
  s->density_changed = true;
}

// The compositor's first configure has arrived by the time a session is open.
// When it names a size other than the one opened at (a tile, an embedded
// shell's view), take it now, before the app draws: left to the first
// dispatch, a frame or two at the old size reach the compositor first.
void take_first_size(JNIEnv* env, PresentSession* s) {
  if (s->view == nullptr || !(s->is_gl || s->deferred))
    return;
  take_display_scale(env, s);
  int rw = 0, rh = 0;
  if (!s->presenter->take_resize(&rw, &rh))
    return;
  if (s->is_gl)
    gl_session_resize(env, s, rw, rh);
  else
    view_session_resize(env, s, rw, rh);
}

// The turn the app asks to be shown at (HostBootstrap: the activity's
// android:screenOrientation, or setRequestedOrientation): a
// wl_output.transform value, 0 for none. The presenter follows it where the
// window may be turned, and the app is told the turned size as it is told any
// resize. Before a session is open (sp 0) it is only kept, and the first size
// taken is the turned one. ACL_ROTATION=off: the window is never turned.
// Main thread.
void JNICALL PresentDriver_nSetOrientation(JNIEnv* env,
                                           jclass,
                                           jlong sp,
                                           jint transform) {
  static const bool off = [] {
    const char* v = std::getenv("ACL_ROTATION");
    return v != nullptr && std::string_view(v) == "off";
  }();
  wm::set_rotation_wanted(off ? 0 : static_cast<int>(transform));
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s == nullptr || !s->presenter)
    return;
  take_first_size(env, s);
  // A turn to the other side leaves the size as it is, and the turn goes to
  // the compositor with a frame: draw one whatever the idle gate thinks.
  if (g_force_record_pulse.load(std::memory_order_relaxed) < 3)
    g_force_record_pulse.store(3, std::memory_order_relaxed);
}

// Whether the Activity in front hides its system bars (HostBootstrap). The
// presenter asks the compositor for a fullscreen window where its window may
// be one, and the size that comes back is taken up as any resize. Before a
// session is open (sp 0) it is only kept. Main thread.
void JNICALL PresentDriver_nSetFullscreen(JNIEnv* env,
                                          jclass,
                                          jlong sp,
                                          jboolean wanted) {
  wm::set_fullscreen_wanted(wanted == JNI_TRUE);
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s != nullptr && s->presenter)
    take_first_size(env, s);
}

// Whether a window of the app asks for the screen to stay on (HostBootstrap).
// Before a session is open (sp 0) it is only kept. Main thread.
void JNICALL PresentDriver_nSetKeepScreenOn(JNIEnv*,
                                            jclass,
                                            jlong sp,
                                            jboolean wanted) {
  wm::set_keep_screen_on(wanted == JNI_TRUE);
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s != nullptr && s->presenter)
    s->presenter->follow_keep_screen_on();
}

// The window off the screen, the session kept (IPresenter::hide_window), for
// either present. What the render thread has begun is let finish first: a
// frame committed after the window is unmapped would be a protocol error.
// The GL present's vsync timer is stopped, so a hidden app wakes for nothing.
jboolean JNICALL PresentDriver_nHideWindow(JNIEnv*, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s == nullptr || !s->presenter)
    return JNI_FALSE;
  for (int i = 0; i < 250 && s->rthread && s->rthread->busy(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  if (!s->presenter->hide_window())
    return JNI_FALSE;
  if (s->vsync_fd >= 0) {
    const itimerspec off{};
    ::timerfd_settime(s->vsync_fd, 0, &off, nullptr);
  }
  return JNI_TRUE;
}

jboolean JNICALL PresentDriver_nShowWindow(JNIEnv*, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s == nullptr || !s->presenter)
    return JNI_FALSE;
  const bool ok = s->presenter->show_window();
  if (s->vsync_fd >= 0) {
    itimerspec its{};
    its.it_value.tv_nsec = 16'666'666;
    its.it_interval.tv_nsec = 16'666'666;  // 60 Hz, as create_gl_session_core
    ::timerfd_settime(s->vsync_fd, 0, &its, nullptr);
  }
  return ok ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL PresentDriver_nDispatch(JNIEnv* env, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s == nullptr || !s->presenter)
    return JNI_FALSE;
  const bool ok =
      s->presenter->dispatch();  // runs input callbacks; wp_presentation
                                 // OnPresented lands here
  if (s->view != nullptr && (s->is_gl || s->deferred)) {
    take_display_scale(env, s);
    int rw = 0, rh = 0;
    if (s->presenter->take_resize(&rw, &rh)) {
      if (s->is_gl)
        gl_session_resize(env, s, rw, rh);
      else
        view_session_resize(env, s, rw, rh);
    }
    // The keyboard went and the window stayed lower: that is its size now.
    if (s->keyboard_size && !ime_up(s))
      tell_window_size(env, s, false);
  }
  // Sample the latest real presentation feedback (present thread == OnPresented
  // thread) for the RenderThread to forward to Chromium's WebView compositor
  // next frame.
  std::uint64_t pn = 0;
  std::uint32_t rn = 0, fl = 0;
  if (s->presenter->last_present_feedback(&pn, &rn, &fl)) {
    s->pf_present_ns.store(pn, std::memory_order_relaxed);
    s->pf_refresh_ns.store(rn, std::memory_order_relaxed);
    s->pf_flags.store(fl, std::memory_order_relaxed);
  }
  return ok ? JNI_TRUE : JNI_FALSE;
}
// The input phase of a frame: the finger's moves for it.
void JNICALL PresentDriver_nInputFrame(JNIEnv*, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s == nullptr || !s->presenter)
    return;
  static const bool on = [] {
    const char* e = std::getenv("ACL_TOUCH_RESAMPLE");
    return e == nullptr || *e != '0';
  }();
  s->touch_by_frame = on;
  if (!s->touch_moves.waiting())
    return;
  for (const auto& m : s->touch_moves.take(
           static_cast<std::int64_t>(s->presenter->frame_time_ns())))
    present_deliver_input(s, wm::InputEvent{m.at}, m.time_ns);
}
// Readable when a frame is done that was still being drawn at its tick; -1
// where the present thread draws.
jint JNICALL PresentDriver_nFrameDoneFd(JNIEnv*, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  return s != nullptr && s->rthread ? s->rthread->done_fd : -1;
}
// Such a frame is done: whether the tick's traversal is still to run.
jboolean JNICALL PresentDriver_nFrameDone(JNIEnv*, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s == nullptr || !s->rthread)
    return JNI_FALSE;
  eventfd_t n = 0;
  (void)::eventfd_read(s->rthread->done_fd, &n);
  return s->traversal_owed && !s->rthread->busy() ? JNI_TRUE : JNI_FALSE;
}
void JNICALL PresentDriver_nDispatchRepeat(JNIEnv*, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s != nullptr && s->presenter)
    s->presenter->dispatch_repeat();
}
void JNICALL PresentDriver_nSetVsyncDelivered(JNIEnv*, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s != nullptr && s->vsync_set_immediate != nullptr)
    s->vsync_set_immediate(0);
}
// Clock a vsync if the compositor is ready and a frame was requested. Returns
// 0 when there is nothing to wait for (delivered, or not ready), else the
// nanoseconds after which the caller must ask again: the rate cap held the
// vsync back, and no compositor event is coming to wake the loop for it.
jlong JNICALL PresentDriver_nMaybeDeliverVsync(JNIEnv* env, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s == nullptr || !s->presenter || s->deliver_vsync == nullptr)
    return 0;
  const bool rdy = s->presenter->ready();
  const bool pend = (s->vsync_pending == nullptr || s->vsync_pending() != 0);
  static int diag = 0;
  if (diag < 8) {
    log::i(kTag, "PresentDriver.vsync: ready={} pending={}", rdy, pend);
    ++diag;
  }
  if (!rdy && pend) {
    // A tick that may never be answered is taken after a while instead.
    const std::uint64_t wait = s->presenter->ready_in_ns();
    return wait == 0 ? 0 : static_cast<jlong>(wait);
  }
  if (!(rdy && pend))
    return 0;
  // Cap delivery to at most one per refresh period. The normal path already
  // paces on the compositor's wl_surface.frame callback (>= refresh), but
  // ready()'s ACL_IGNORE_SUSPEND / occlusion branch bypasses that gate
  // (dmabuf_presenter.cpp) and would free-run at ~1000fps — which beats the
  // app's ~60fps recomposition into a visible overlay shimmer. This wall-clock
  // floor bounds it to the display rate in every path (a no-op when the
  // frame-callback already spaced the vsyncs). Opt out with ACL_NO_VSYNC_CAP.
  //
  // An early vsync is held, not dropped. A compositor may answer a frame
  // callback at once (sway does for the first commits of a new toplevel, and
  // always on its headless backend); it then has nothing more to send, so a
  // dropped vsync would stop the loop for good.
  static const bool cap = std::getenv("ACL_NO_VSYNC_CAP") == nullptr;
  if (cap) {
    static std::uint64_t last_deliver_ns = 0;
    const std::uint64_t now = present_now_ns();
    const std::uint64_t wait = vsync_cap_wait_ns(
        now, last_deliver_ns, s->pf_refresh_ns.load(std::memory_order_relaxed));
    if (wait != 0)
      return static_cast<jlong>(wait);
    last_deliver_ns = now;
  }
  s->vsync_ns = s->presenter->frame_time_ns();
  s->deliver_vsync(env, static_cast<jlong>(s->vsync_ns));
  return 0;
}
#if ACL_HAVE_GL
// The plane is a SurfaceView's of this size, whose Surface holds `handle`:
// another process the app sends that Surface to draws on it. Present thread.
void begin_plane_surface(PresentSession* s, jlong handle, int w, int h) {
  if (s == nullptr || !s->presenter)
    return;
  wm::IPresenter* p = s->presenter.get();
  constexpr std::uint32_t kDrmXrgb8888 = 0x34325258;  // 'XR24'
  PlaneSink sink;
  // The place is the view's, which the presenter was told (set_video_bounds).
  sink.show = [p](const gfx::DmabufFrame& f) {
    p->present_video(f, 0, 0, static_cast<int>(f.width),
                     static_cast<int>(f.height));
  };
  sink.hide = [p] { p->hide_video(); };
  plane_surface_begin(handle, w, h,
                      s->pf_refresh_ns.load(std::memory_order_relaxed),
                      p->modifiers_for(kDrmXrgb8888), std::move(sink));
}
#endif
// Create a real MediaCodec-decodable producer Surface handle (a ReaderCtx over
// a BufferQueue) for an app's on-screen video SurfaceView (e.g. media3
// PlayerView's content SurfaceView). HostBootstrap assigns this to the
// SurfaceView's Surface.mNativeObject and fires surfaceCreated, so the app
// calls player.setVideoSurface(realSurface) — which makes ExoPlayer's video
// renderer RENDER (not skip to a PlaceholderSurface). The pool size is nominal
// (MediaCodec queue_imported's external decoder AHBs at the real frame size),
// so 0,0 (→64×64) is fine. Returns the ReaderCtx as a jlong (0 on failure).
jlong JNICALL PresentDriver_nMakeVideoSurface(JNIEnv* env,
                                              jclass,
                                              jlong sp,
                                              jint w,
                                              jint h,
                                              jlong again) {
#if ACL_HAVE_GL
  const jlong handle = again != 0
                           ? again
                           : image_reader_make_producer(
                                 env, static_cast<int>(w), static_cast<int>(h));
  if (handle != 0) {
    wm::set_video_plane_surface(handle);
    begin_plane_surface(reinterpret_cast<PresentSession*>(sp), handle, w, h);
  }
  return handle;
#else
  (void)again;
  (void)sp;
  (void)env;
  (void)w;
  (void)h;
  return 0;
#endif
}
// Position the video HW-plane (wl_subsurface) at the SurfaceView's on-screen
// rect (app-surface coords).
void JNICALL PresentDriver_nSetVideoBounds(JNIEnv*,
                                           jclass,
                                           jlong sp,
                                           jint x,
                                           jint y,
                                           jint w,
                                           jint h) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s == nullptr || !s->presenter)
    return;
  s->presenter->set_video_bounds(static_cast<int>(x), static_cast<int>(y),
                                 static_cast<int>(w), static_cast<int>(h));
#if ACL_HAVE_GL
  plane_surface_resize(static_cast<int>(w), static_cast<int>(h));
#endif
}
// The SurfaceView whose Surface held `handle` has no surface any more.
void JNICALL PresentDriver_nPlaneSurfaceGone(JNIEnv*, jclass, jlong handle) {
#if ACL_HAVE_GL
  if (handle != 0) {
    wm::clear_video_plane_surface(handle);
    plane_surface_end(handle);
  }
#else
  (void)handle;
#endif
}
// Where a SurfaceView that an engine draws GL into is, its size, whether its
// plane goes over the app's surface, and whether the view asked for a format
// with alpha (see GlPlane). No size: the view is gone, and its plane is
// hidden. Present thread.
void JNICALL PresentDriver_nSetGlPlane(JNIEnv*,
                                       jclass,
                                       jlong sp,
                                       jint x,
                                       jint y,
                                       jint w,
                                       jint h,
                                       jboolean on_top,
                                       jboolean alpha) {
#if ACL_HAVE_GL
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s == nullptr || !s->presenter)
    return;
  constexpr std::uint32_t kDrmXrgb8888 = 0x34325258;  // 'XR24'
  constexpr std::uint32_t kDrmArgb8888 = 0x34325241;  // 'AR24'
  if (w <= 0 || h <= 0) {
    plane_surface_end(1);
    if (g_gl_plane.w.exchange(0) > 0)
      s->presenter->hide_video();
    g_gl_plane.h.store(0);
    // The plane is a decoder's again, and a decoder's goes under.
    if (g_gl_plane.on_top.exchange(false))
      s->presenter->set_video_on_top(false);
    g_gl_plane.alpha.store(false);
    wm::set_video_plane_taken(false);
    return;
  }
  wm::set_video_plane_taken(true);
  const bool top = on_top != JNI_FALSE;
  if (g_gl_plane.on_top.exchange(top) != top)
    s->presenter->set_video_on_top(top);
  g_gl_plane.alpha.store(alpha != JNI_FALSE);
  // Called every frame, and nearly always with what it was told before.
  if (g_gl_plane.x.load() == x && g_gl_plane.y.load() == y &&
      g_gl_plane.w.load() == w && g_gl_plane.h.load() == h)
    return;
  {
    std::lock_guard<std::mutex> lk(g_gl_plane.mtx);
    if (g_gl_plane.mods_xrgb.empty())
      g_gl_plane.mods_xrgb = s->presenter->modifiers_for(kDrmXrgb8888);
    if (g_gl_plane.mods_argb.empty())
      g_gl_plane.mods_argb = s->presenter->modifiers_for(kDrmArgb8888);
  }
  g_gl_plane.x.store(static_cast<int>(x));
  g_gl_plane.y.store(static_cast<int>(y));
  // 1 is HostBootstrap.GL_PLANE_SURFACE, what the view's Surface holds.
  if (g_gl_plane.w.load() == 0)
    begin_plane_surface(s, 1, static_cast<int>(w), static_cast<int>(h));
  else
    plane_surface_resize(static_cast<int>(w), static_cast<int>(h));
  g_gl_plane.w.store(static_cast<int>(w));
  g_gl_plane.h.store(static_cast<int>(h));
  s->presenter->set_video_bounds(static_cast<int>(x), static_cast<int>(y),
                                 static_cast<int>(w), static_cast<int>(h));
#else
  (void)sp;
  (void)x;
  (void)y;
  (void)w;
  (void)h;
  (void)on_top;
  (void)alpha;
#endif
}
// The eventfd the decode thread signals after a video frame is ready; the
// present loop epolls it so video advances without waiting for a UI frame /
// input event. -1 if the presenter has no wake fd.
jint JNICALL PresentDriver_nVideoWakeFd(JNIEnv*, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  return (s != nullptr && s->presenter)
             ? static_cast<jint>(s->presenter->video_wake_fd())
             : -1;
}
// Present-thread: drain the wake eventfd + commit the pending video frame +
// flush.
jboolean JNICALL PresentDriver_nPumpVideo(JNIEnv*, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  return s == nullptr || !s->presenter || s->presenter->pump_video()
             ? JNI_TRUE
             : JNI_FALSE;
}
// Mark the video SurfaceView's RenderNode as a hole-punch: the graphics_jni
// walk clears its rect to transparent so the video wl_subsurface (stacked below
// the ARGB toplevel) shows through, with the app UI compositing on top.
// `renderNode` is the SurfaceView's View.mRenderNode native handle (an
// AclRenderNode*); HostBootstrap reads it reflectively. Routed through
// graphics_jni via dlsym.
void JNICALL PresentDriver_nSetVideoPunchHole(JNIEnv*,
                                              jclass,
                                              jlong /*sp*/,
                                              jlong renderNode,
                                              jboolean on) {
  static auto f = reinterpret_cast<void (*)(jlong, int)>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_set_punch_hole"));
  if (f != nullptr && renderNode != 0)
    f(renderNode, on == JNI_TRUE ? 1 : 0);
}
// Build a gfx::DmabufFrame from a produced PresentDmabuf and present it; logs +
// bumps the presented- frame count. Shared by the immediate path and the
// deferred RenderThread path. Returns false if the dma-buf is invalid or submit
// failed (caller keepalives).
static bool present_submit(PresentSession* s,
                           const PresentDmabuf& f,
                           int slot) {
  // A frame with no dma-buf from a producer that was given the surface is
  // already on it (acl_graphics_gpu_set_wayland_surface).
  if (f.fd < 0 && (s->swapchain_asked || s->swapchain_offered) && f.width > 0 &&
      f.height > 0) {
    if (!s->presenter->submit_external(static_cast<int>(f.width),
                                       static_cast<int>(f.height)))
      return false;
  } else {
    if (f.fd < 0)
      return false;
    gfx::DmabufFrame fr{};
    fr.fd = f.fd;
    fr.width = f.width;
    fr.height = f.height;
    fr.plane_count = f.plane_count;
    for (std::uint32_t i = 0; i < f.plane_count && i < 4; ++i) {
      fr.planes[i].offset = f.offsets[i];
      fr.planes[i].stride = f.strides[i];
    }
    fr.modifier = f.modifier;
    fr.drm_format = f.drm_format;
    fr.modifier_tiled = f.modifier != 0;
    bool shown = false;
#if ACL_HAVE_GL
    // ACL_PRESENT_EGL: draw the frame to an EGL window on the toplevel. The
    // window is made at the first frame, on this thread, which is the one
    // that presents every later frame. Where it cannot be made the frames go
    // to the compositor as dma-bufs, as without the variable.
    if (s->egl_window_asked && s->egl_blit == nullptr) {
      std::string err;
      s->egl_blit = gfx::EglBlit::Create(
          s->presenter->gl_display(), s->presenter->gl_surface(),
          static_cast<int>(f.width), static_cast<int>(f.height), &err);
      if (s->egl_blit == nullptr) {
        log::w(kTag, "present: no EGL window ({}); presenting dma-bufs", err);
        s->egl_window_asked = false;
      }
    }
    if (s->egl_blit != nullptr) {
      std::string err;
      const int blit_slot = slot >= 0 && slot < gfx::EglBlit::kSlots ? slot : 0;
      s->presenter->arm_external();  // rides the window's own commit
      if (!s->egl_blit->present(fr, blit_slot, &err)) {
        static bool once = false;
        if (!std::exchange(once, true))
          log::w(kTag, "present: EGL window frame failed: {}", err);
        return false;
      }
      if (!s->presenter->submit_external(static_cast<int>(f.width),
                                         static_cast<int>(f.height)))
        return false;
      shown = true;
    }
#endif
    if (slot >= 0 && slot < static_cast<int>(s->slot_vsync_ns.size()))
      s->presenter->set_content_time(s->slot_vsync_ns[slot]);
    if (!shown && !s->presenter->submit(fr, slot))
      return false;
  }
  // ACL_PRESENT_DEFER_DEBUG=1: log EVERY submit with its buffer slot. The
  // periodic log below only fires on frame 0 and every 60th, which reads as
  // "only frame 0 was presented" for any app that presents slowly -- exactly
  // the apps being diagnosed.
  static const bool submit_debug = [] {
    const char* v = std::getenv("ACL_PRESENT_DEFER_DEBUG");
    return v != nullptr && *v != '\0' && *v != '0';
  }();
  if (submit_debug)
    log::i(kTag, "present_submit: frame {} slot {} fd {}", s->frames, slot,
           f.fd);
  // Jank probe (ACL_FRAME_STATS): present-to-present INTERVALS are the
  // smoothness signal — a scroll is smooth only if a4l hits every vsync. Every
  // 120 presents, report p50/p99/max interval and the count over 1.5x the
  // refresh period (a missed vsync = a dropped frame). Refresh comes from the
  // real wp_presentation feedback (s->pf_refresh_ns); 60Hz assumed until it
  // arrives. Averages hide jank — the render path already averages sub-ms
  // (ACL_FRAME_STATS record/raster), so drops here would be GC pauses / heavy
  // app-logic frames / pacing hiccups, not raster cost.
  static const bool jank_stats = std::getenv("ACL_FRAME_STATS") != nullptr;
  if (jank_stats) {
    static std::uint64_t j_last_ns = 0, j_n = 0, j_drops = 0;
    static double j_ring[256];
    static std::size_t j_ri = 0, j_have = 0;
    const std::uint64_t now = present_now_ns();
    if (j_last_ns != 0) {
      const double intv_ms = (now - j_last_ns) / 1e6;
      j_ring[j_ri++ % 256] = intv_ms;
      if (j_have < 256)
        ++j_have;
      const std::uint32_t rns =
          s->pf_refresh_ns.load(std::memory_order_relaxed);
      const double refresh_ms = rns > 0 ? rns / 1e6 : 16.667;
      if (intv_ms > 1.5 * refresh_ms)
        ++j_drops;
      if (++j_n % 120 == 0) {
        std::vector<double> v(j_ring, j_ring + j_have);
        std::sort(v.begin(), v.end());
        const double p50 = v[v.size() / 2], p99 = v[(v.size() * 99) / 100],
                     mx = v.back();
        log::i(kTag,
               "jank-stats: {} presents, interval p50 {:.1f}ms p99 {:.1f}ms "
               "max {:.1f}ms; "
               "{} dropped (>{:.1f}ms, refresh {:.1f}ms)",
               j_n, p50, p99, mx, j_drops, 1.5 * refresh_ms, refresh_ms);
      }
    }
    // Input->present latency: wall time and frame-lag from an input event to
    // the present that reflects it. Measures a4l's INTERNAL response (dispatch
    // + record + raster + submit + pipeline depth); it excludes compositor
    // transport, vsync-arrival quantization, and scanout, so it's a lower bound
    // on finger-to-photons. frame_lag=0 => same-tick (immediate mode); 1 => one
    // vsync behind (deferred).
    if (s->in_pending) {
      static std::uint64_t il_n = 0, il_sum_us = 0, il_max_us = 0,
                           il_lag_sum = 0, il_lag_max = 0;
      const std::uint64_t lat_us = (now - s->in_ts) / 1000;
      const std::uint64_t lag = s->frames - s->in_frame;
      il_sum_us += lat_us;
      if (lat_us > il_max_us)
        il_max_us = lat_us;
      il_lag_sum += lag;
      if (lag > il_lag_max)
        il_lag_max = lag;
      if (++il_n % 120 == 0)
        log::i(kTag,
               "input-latency: {} samples, {:.2f}ms avg {:.2f}ms max "
               "(internal); frame-lag {:.2f} avg {} max",
               il_n, il_sum_us / 120.0 / 1000.0, il_max_us / 1000.0,
               il_lag_sum / 120.0, il_lag_max);
      if (il_n % 120 == 0) {
        il_sum_us = 0;
        il_max_us = 0;
        il_lag_sum = 0;
        il_lag_max = 0;
      }
      s->in_pending = false;
    }
    j_last_ns = now;
  }
  if (s->frames == 0) {
    wm::shown_window().shown();
    log::i(kTag,
           "startup: time-to-first-frame {}ms (process start -> first present)",
           (present_now_ns() - g_proc_start_ns) / 1000000ull);
  }
  if (s->frames == 0 || s->frames % 60 == 0)
    log::i(kTag, "PresentDriver: frame {} presented ({}x{}) — looper-driven",
           s->frames, f.width, f.height);
  ++s->frames;
  return true;
}
// A view of the window asked to be drawn again (View.invalidate reaching the
// window's parent, org.acl.internal.WindowParent). Its new content is recorded
// only when the frame is drawn, after the idle gate has looked, so the gate
// takes this as a change too. Cleared by the gate that sees it.
std::atomic<bool> g_view_invalidated{false};
void JNICALL PresentDriver_nViewInvalidated(JNIEnv*, jclass) {
  g_view_invalidated.store(true, std::memory_order_relaxed);
}
// Two fingers spreading, closing or turning
// (ACL_TEST_PINCH="cx,cy,from,to,at[,degrees][;...]"): `at` counts as
// ACL_TEST_TAP's does, `degrees` is clockwise. The fingers go through
// TouchPointers, as the compositor's do, one step a call.
void run_test_pinch(PresentSession* s,
                    const std::function<bool(long)>& reached) {
  struct Pinch {
    float cx, cy, from, to;
    long at;
    float degrees;
    int step;
  };
  static std::vector<Pinch> pinches;
  static bool parsed = false;
  if (!parsed) {
    parsed = true;
    const char* p = std::getenv("ACL_TEST_PINCH");
    while (p != nullptr && *p != 0) {
      Pinch t{};
      if (std::sscanf(p, "%f,%f,%f,%f,%ld,%f", &t.cx, &t.cy, &t.from, &t.to,
                      &t.at, &t.degrees) >= 5)
        pinches.push_back(t);
      const char* semi = std::strchr(p, ';');
      p = semi != nullptr ? semi + 1 : nullptr;
    }
  }
  constexpr int kSteps = 30;
  static wm::TouchPointers fingers;
  for (auto& t : pinches) {
    if (t.step > kSteps || !reached(t.at))
      continue;
    const float done = static_cast<float>(t.step) / kSteps;
    const float half = (t.from + (t.to - t.from) * done) / 2;
    const float turn = t.degrees * done * std::numbers::pi_v<float> / 180;
    const float dx = half * std::cos(turn), dy = half * std::sin(turn);
    const auto send = [&](const std::optional<wm::PointerInput>& ev) {
      if (ev)
        present_deliver_input(s, *ev);
    };
    if (t.step == 0) {
      send(fingers.down(1, t.cx - dx, t.cy - dy, false));
      send(fingers.down(2, t.cx + dx, t.cy + dy, false));
    } else {
      fingers.motion(1, t.cx - dx, t.cy - dy);
      fingers.motion(2, t.cx + dx, t.cy + dy);
      send(fingers.frame());
    }
    if (t.step++ == kSteps) {
      send(fingers.up(1));
      send(fingers.up(2));
    }
    return;  // one pinch at a time
  }
}

// DIAG: env-gated synthetic tap(s) (ACL_TEST_TAP="x,y[,frame]" — or a
// ';'-separated LIST "x,y,t;x,y,t;…" to script a navigation flow, e.g. tap a
// card then its back arrow). Each tap injects Down then Up (2 frames later,
// or +80ms under ACL_TEST_MS) so it registers as a real click. ACL_TEST_HOLD
// skips the Up (keeps the pressed state for a capture). Run from both the view
// present loop (nTraverse) and a GL session's vsync (nGlVsync), so a game that
// draws with its own GL can be tapped too.
struct TestTap {
  float x, y;
  long at;
  int state;  // 0 waits, 1 is down, 2 is done
  std::uint64_t down_ms;
};
std::vector<TestTap> g_test_taps;  // the main thread's

void run_test_taps(PresentSession* s,
                   const std::function<bool(long)>& reached,
                   std::uint64_t elapsed_ms,
                   bool test_ms) {
  std::vector<TestTap>& taps = g_test_taps;
  static bool tap_parsed = false;
  if (!tap_parsed) {
    tap_parsed = true;
    if (const char* t = std::getenv("ACL_TEST_TAP")) {
      for (const char* p = t; p != nullptr && *p;) {
        float x = 0, y = 0;
        long at = 120;
        if (std::sscanf(p, "%f,%f,%ld", &x, &y, &at) >= 2)
          taps.push_back({x, y, at, 0, 0});
        const char* semi = std::strchr(p, ';');
        p = semi != nullptr ? semi + 1 : nullptr;
      }
    }
  }
  {
    const bool hold = std::getenv("ACL_TEST_HOLD") != nullptr;
    for (auto& tp : taps) {
      if (tp.state == 0 && reached(tp.at)) {
        log::i(kTag, "input: synthetic TAP down at ({},{})", tp.x, tp.y);
        present_deliver_input(
            s, wm::PointerInput{wm::PointerInput::Action::Down, tp.x, tp.y});
        tp.state = 1;
        tp.down_ms = elapsed_ms;
      } else if (tp.state == 1 && !hold &&
                 (test_ms
                      ? (elapsed_ms - tp.down_ms >= 80)
                      : s->frames >= static_cast<std::uint64_t>(tp.at) + 2)) {
        present_deliver_input(
            s, wm::PointerInput{wm::PointerInput::Action::Up, tp.x, tp.y});
        log::i(kTag, "input: synthetic TAP up at ({},{})", tp.x, tp.y);
        tp.state = 2;
      }
    }
  }
}

// DIAG: ACL_TEST_TAP by the clock. The present loop runs the taps when it
// traverses, so a tap whose time comes while the loop is not traversing waits
// for a frame, which the tap itself may be the one to cause. With ACL_TEST_MS
// the loop also calls this from a timer of its own. No timer is made where
// the two variables are not set. Runs what is due and
// returns the milliseconds to the next down or up, or -1 when none is left
// (or the taps go by frame count).
jlong JNICALL PresentDriver_nTestTaps(JNIEnv*, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  static const bool by_clock = std::getenv("ACL_TEST_TAP") != nullptr &&
                               std::getenv("ACL_TEST_MS") != nullptr;
  if (s == nullptr || !by_clock)
    return -1;
  const std::uint64_t elapsed_ms =
      (present_now_ns() - g_proc_start_ns) / 1000000ull;
  run_test_taps(
      s, [&](long p) { return elapsed_ms >= static_cast<std::uint64_t>(p); },
      elapsed_ms, true);
  const bool hold = std::getenv("ACL_TEST_HOLD") != nullptr;
  jlong next = -1;
  for (const TestTap& tp : g_test_taps) {
    jlong in = -1;
    if (tp.state == 0)
      in = std::max<jlong>(0, tp.at - static_cast<jlong>(elapsed_ms));
    else if (tp.state == 1 && !hold)
      in = std::max<jlong>(0, 80 - static_cast<jlong>(elapsed_ms - tp.down_ms));
    if (in >= 0 && (next < 0 || in < next))
      next = in;
  }
  return next;
}

// The GPU refused an app's first frame, so none will come: no window would ever
// show, and the app would run on unseen. Says why and ends the process, with
// the code of an app that could not be launched.
[[noreturn]] void stop_without_gpu() {
  log::e(kTag,
         "cannot draw: neither Vulkan nor OpenGL ES started (the acl-gpu "
         "lines above say where). a4l draws apps with Vulkan 1.1, or with "
         "OpenGL ES; install the GPU's Mesa or vendor driver. Stopping.");
  shutdown::exit_now(3);
}

void JNICALL PresentDriver_nTraverse(JNIEnv* env, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s == nullptr || !s->presenter)
    return;
  static int tdiag = 0;
  if (tdiag < 4) {
    log::i(kTag, "PresentDriver.nTraverse: entered (frame {})", s->frames);
    ++tdiag;
  }
  // Synthetic-input trigger: by presented-frame count by default, or by wall-ms
  // since process start when ACL_TEST_MS is set. Frame-count is unreliable when
  // the idle gate freezes s->frames (static app) or when free-running inflates
  // it — wall-ms fires at a real time regardless. Used by the DRAG/FLING hooks
  // so a swipe lands after an app's launch settles (e.g. ACL_TEST_MS=1 +
  // frame=4000).
  static const bool test_ms = std::getenv("ACL_TEST_MS") != nullptr;
  const std::uint64_t elapsed_ms =
      (present_now_ns() - g_proc_start_ns) / 1000000ull;
  const auto reached = [&](long p) {
    return test_ms ? elapsed_ms >= static_cast<std::uint64_t>(p)
                   : s->frames >= static_cast<std::uint64_t>(p);
  };
  run_test_taps(s, reached, elapsed_ms, test_ms);
  run_test_pinch(s, reached);
  // DIAG: env-gated synthetic drag
  // (ACL_TEST_DRAG="x1,y1,x2,y2[,frame[,steps]]") — Down at (x1,y1) once the
  // loop reaches frame N, interpolated Moves to (x2,y2) over the next `steps`
  // frames (12), then Up. Touch-drawing apps (S.N.A.K.E's fading-stroke canvas)
  // only produce content from a drag gesture, not a tap.
  // ACL_TEST_DRAG_FINGER=1: the drag is a finger's, as a touchscreen's is
  // (one contact), and not a mouse's: an edge swipe is then the back gesture.
  static const bool drag_finger = [] {
    const char* f = std::getenv("ACL_TEST_DRAG_FINGER");
    return f != nullptr && *f == '1';
  }();
  const auto drag_event = [](wm::PointerInput::Action action, float x,
                             float y) {
    wm::PointerInput p{action, x, y};
    if (drag_finger) {
      p.count = 1;
      p.contacts[0] = {0, x, y};
    }
    return p;
  };
  static float drg[4] = {-1.f, 0.f, 0.f, 0.f};
  static long drag_frame = 120;
  static int drag_step = -1;  // -1 = not started; 0..kSteps = in progress
  static bool drag_parsed = false;
  static int drag_steps = 12;
  if (!drag_parsed) {
    drag_parsed = true;
    if (const char* d = std::getenv("ACL_TEST_DRAG")) {
      float a = 0, b = 0, c = 0, e = 0;
      long fr = 120;
      int steps = drag_steps;
      if (std::sscanf(d, "%f,%f,%f,%f,%ld,%d", &a, &b, &c, &e, &fr, &steps) >=
          4) {
        drg[0] = a;
        drg[1] = b;
        drg[2] = c;
        drg[3] = e;
        drag_frame = fr;
        drag_steps = std::max(1, steps);
      }
    }
  }
  if (drg[0] >= 0.f) {
    if (drag_step < 0 && reached(drag_frame)) {
      present_deliver_input(
          s, drag_event(wm::PointerInput::Action::Down, drg[0], drg[1]));
      log::i(kTag, "input: synthetic DRAG down at ({},{})", drg[0], drg[1]);
      drag_step = 0;
    } else if (drag_step >= 0 && drag_step < drag_steps) {
      ++drag_step;
      const float t =
          static_cast<float>(drag_step) / static_cast<float>(drag_steps);
      const float x = drg[0] + (drg[2] - drg[0]) * t;
      const float y = drg[1] + (drg[3] - drg[1]) * t;
      present_deliver_input(s,
                            drag_event(wm::PointerInput::Action::Move, x, y));
      if (drag_step == drag_steps) {
        present_deliver_input(
            s, drag_event(wm::PointerInput::Action::Up, drg[2], drg[3]));
        log::i(kTag, "input: synthetic DRAG up at ({},{})", drg[2], drg[3]);
      }
    }
  }
  // DIAG: env-gated REPEATING fling (ACL_TEST_FLING="cx,cy,dy,gap[,start]") —
  // sustains scrolling for jank measurement: from `start` (frame 120 by
  // default; milliseconds under ACL_TEST_MS), a fling every `gap` frames, each
  // a Down, four fast Moves totalling dy, and an Up (runtime/test_fling.h). A
  // late start lets a tap open the screen to scroll first. Pair with
  // ACL_FRAME_STATS on a scrolling list to sample present intervals under
  // continuous scroll.
  static acl::runtime::TestFling fling;
  static bool fl_parsed = false;
  if (!fl_parsed) {
    fl_parsed = true;
    fling.parse(std::getenv("ACL_TEST_FLING"));
  }
  if (fling.active()) {
    acl::runtime::FlingEvent ev[2];
    const int n = fling.step(
        test_ms ? static_cast<long>(elapsed_ms) : static_cast<long>(s->frames),
        test_ms, ev);
    for (int i = 0; i < n; ++i) {
      using K = acl::runtime::FlingEvent::Kind;
      const auto action = ev[i].kind == K::Down ? wm::PointerInput::Action::Down
                          : ev[i].kind == K::Up
                              ? wm::PointerInput::Action::Up
                              : wm::PointerInput::Action::Move;
      present_deliver_input(s, wm::PointerInput{action, ev[i].x, ev[i].y});
    }
  }
  // DIAG: env-gated synthetic text (ACL_TEST_TYPE="text") — commit `text` to
  // the focused editor's InputConnection at frame 200 (simulates a compositor
  // IME commit). Tests InputConnection routing to a real EditText without a
  // physical keyboard / OSK. Pair with ACL_TEST_TAP to focus the field.
  static bool typed = false;
  if (const char* tt = std::getenv("ACL_TEST_TYPE")) {
    if (!typed && s->frames >= 200) {
      typed = true;
      log::i(kTag, "input: synthetic TYPE \"{}\"", tt);
      present_deliver_input(
          s, wm::TextInput{std::string(tt), false,
                           static_cast<int>(std::string(tt).size())});
    }
  }
  // DIAG: env-gated synthetic keystrokes (ACL_TEST_KEYS="sym1,sym2,..." xkb
  // keysyms — for ASCII the keysym equals the codepoint) — Down+Up each at
  // frame 200. Tests the physical-keyboard path (wl_keyboard -> keysym ->
  // printable commit / KeyEvent). e.g. "104,101,108,108,111" = h,e,l,l,o. A 'd'
  // or 'u' prefix sends ONLY a down or up (to HOLD a modifier across other
  // keys), e.g. "d65505,65363,65363,u65505,65288" = Shift-hold, Right, Right,
  // Shift-release, Backspace (selects two chars then deletes the selection).
  // 65505=Shift_L 65363=Right 65288=BackSpace. Fires at frame 200 by default;
  // ACL_TEST_KEYS_AT overrides the trigger (frames, or ms under ACL_TEST_MS) so
  // a key sequence can land after a navigation settles (e.g. BACK after a card
  // tap).
  static const long keys_at = [] {
    const char* v = std::getenv("ACL_TEST_KEYS_AT");
    return v ? std::atol(v) : 200;
  }();
  static bool keyed = false;
  if (const char* kk = std::getenv("ACL_TEST_KEYS")) {
    if (!keyed && reached(keys_at)) {
      keyed = true;
      log::i(kTag, "input: synthetic KEYS \"{}\"", kk);
      for (const char* p = kk; *p;) {
        char which = 0;
        if (*p == 'd' || *p == 'u') {
          which = *p;
          ++p;
        }
        char* end = nullptr;
        long sym = std::strtol(p, &end, 10);
        if (end == p)
          break;
        if (sym > 0) {
          const auto down = wm::KeyInput{wm::KeyInput::Action::Down, 0,
                                         static_cast<std::uint32_t>(sym)};
          const auto up = wm::KeyInput{wm::KeyInput::Action::Up, 0,
                                       static_cast<std::uint32_t>(sym)};
          if (which != 'u')
            present_deliver_input(s, down);
          if (which != 'd')
            present_deliver_input(s, up);
        }
        p = end;
        while (*p == ',')
          ++p;
      }
    }
  }
  bool submitted = false;  // a frame went out on this tick
  // Deferred one-frame-behind pipeline: if the RenderThread is still rendering
  // the previous frame, skip this tick WITHOUT blocking — the Looper keeps
  // ticking so the Choreographer drives the WebView renderer's begin-frames
  // while the RT waits on it (the crux of the fix). When the RT is idle,
  // present its just-completed frame, then record + post the next one below.
  if (s->deferred) {
    // The traversal is not lost with the tick: it runs as soon as the frame is
    // done (nFrameDone). Left to the next tick, a frame 1 ms late costs a
    // whole refresh.
    if (s->rthread->busy_tell_done()) {
      s->traversal_owed = true;
      s->presenter->keepalive();
      return;
    }
    s->traversal_owed = false;
    PresentDmabuf done{};
    int done_slot = -1;
    if (s->rthread->take_completed(&done, &done_slot)) {
      if (present_submit(s, done, done_slot))
        submitted = true;
      else
        s->presenter->keepalive();
    }
  }
  // Immediate mode clears + re-arms the GPU canvas on this thread; deferred
  // mode does gpu_begin on the RenderThread (below), so the UI thread touches
  // no GrContext.
  if (!s->deferred && s->gpu_begin(s->w, s->h) == 0) {  // clear + re-arm
    if (s->frames == 0)
      stop_without_gpu();
    log::w(kTag, "PresentDriver.nTraverse: gpu_begin=0");
    s->presenter
        ->keepalive();  // no submit this frame — keep the vsync loop ticking
    return;
  }
  const bool diag = tdiag <= 4;
  // The windows of the Activities on screen under a translucent top one: laid
  // out here, each a traversal of its own, and drawn under the top one below.
  bool underlays = false;
  if (s->m_layout_underlays != nullptr && s->hostbootstrap_cls != nullptr) {
    underlays = env->CallStaticBooleanMethod(s->hostbootstrap_cls,
                                             s->m_layout_underlays, s->w,
                                             s->h) == JNI_TRUE;
    if (env->ExceptionCheck() == JNI_TRUE) {
      env->ExceptionDescribe();
      env->ExceptionClear();
      underlays = false;
    }
  }
  // Whether this traversal lays the tree out anew: the first for this root, or
  // one a view asked for. Read before measure and layout clear the request.
  bool did_layout = s->global_layout_due;
  if (s->m_layout_requested != nullptr)
    did_layout =
        env->CallBooleanMethod(s->view, s->m_layout_requested) == JNI_TRUE ||
        did_layout;
  if (s->m_measure != nullptr && s->m_layout != nullptr) {
    env->CallVoidMethod(s->view, s->m_measure, s->wspec, s->hspec);
    const jint mw = env->CallIntMethod(s->view, s->m_gmw);
    const jint mh = env->CallIntMethod(s->view, s->m_gmh);
    layout_window(env, s, s->view, mw, mh);
    if (diag)
      log::i(kTag, "PresentDriver.nTraverse: measured {}x{}", mw, mh);
    // DIAG (ACL_VIEWTREE_DIAG): decor-tree dump after layout, to pin a blank
    // frame or an input-routing gap to view bounds vs. tree structure. The
    // value is the traversal interval: unset/1 dumps once after the first
    // layout, N>1 dumps every N traversals (up to 6 dumps). A single early dump
    // is misleading for apps that populate the tree asynchronously -- React
    // Native mounts its views well after the first layout, so the one-shot dump
    // shows an empty ReactSurfaceView no matter what the app eventually
    // renders. Counted in TRAVERSALS, not frames: an app that never completes a
    // frame (the case this exists to diagnose) leaves s->frames pinned while
    // traversals keep running.
    static const int vtree_every = [] {
      const char* v = std::getenv("ACL_VIEWTREE_DIAG");
      if (v == nullptr || *v == '\0')
        return 0;
      const int n = std::atoi(v);
      return n > 1 ? n : 1;
    }();
    static long vtree_seen = 0;
    static int vtree_dumps = 0;
    if (vtree_every > 0 && vtree_dumps < 6 &&
        (++vtree_seen % vtree_every) == 0) {
      ++vtree_dumps;
      log::i(
          kTag,
          "PresentDriver.nTraverse: view tree after {} traversals (frame {})",
          vtree_seen, s->frames);
      if (jclass hb = env->FindClass("org/acl/internal/HostBootstrap")) {
        if (jmethodID d = env->GetStaticMethodID(hb, "dumpViewTree",
                                                 "(Landroid/view/View;I)V"))
          env->CallStaticVoidMethod(hb, d, s->view, 0);
        if (env->ExceptionCheck() == JNI_TRUE)
          env->ExceptionClear();
        env->DeleteLocalRef(hb);
      }
    }
  }
  if (env->ExceptionCheck() == JNI_TRUE) {
    env->ExceptionDescribe();
    env->ExceptionClear();
    s->presenter
        ->keepalive();  // measure/layout threw — keep ticking, retry next frame
    return;
  }
  // The tree observer, where ViewRootImpl.performTraversals calls it: global
  // layout after a layout pass, then pre-draw, then draw. A view that waits
  // for its size (OnGlobalLayoutListener) or for the frame before a draw
  // (OnPreDrawListener) is never called otherwise. A pre-draw listener that
  // returns false cancels this frame's draw; the next traversal asks again.
  if (s->m_tree_observer != nullptr && s->hostbootstrap_cls != nullptr) {
    const jboolean cancel = env->CallStaticBooleanMethod(
        s->hostbootstrap_cls, s->m_tree_observer, s->view,
        did_layout ? JNI_TRUE : JNI_FALSE);
    if (env->ExceptionCheck() == JNI_TRUE) {
      env->ExceptionDescribe();
      env->ExceptionClear();
    } else {
      s->global_layout_due = false;
      if (cancel == JNI_TRUE) {
        // With a frame on screen, keepalive() arms the compositor's next
        // callback. Before the first frame there is nothing to arm; the
        // driver clocks the next vsync itself, after every traversal.
        s->presenter->keepalive();
        return;
      }
    }
  }
  // DIAG (Compose draw-path): count draw ops issued during this frame's draw.
  // ~0 => the view tree produced no paint (blank/white frame); high => content
  // draws (issue is elsewhere).
  static auto drawops = reinterpret_cast<std::uint64_t (*)()>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_profile_drawops"));
  const std::uint64_t ops_before = drawops ? drawops() : 0;
  // Force Compose layers to re-record each frame (main content AND overlays).
  // The draw_rendernode drawable fix defers CHILD replay correctly, but a
  // parent layer that Compose caches (never re-records) keeps a STALE display
  // list across a navigation/content change — its drawables still reference the
  // OLD children, so a navigated-to or settled screen (forkyz's Settings/Help,
  // a Dialog/Popup) paints blank. Re-recording the whole tree every frame keeps
  // it fresh. a4l already re-draws every frame, so this trades CPU for correct
  // rendering; the present-root is exempt.
  //
  // ACL_FORCE_RECORD=0 turns it off. It is not free: it invalidates EVERY
  // RenderNode every frame (RenderNode_nIsValid returns false), so
  // View.updateDisplayListIfDirty re-records the whole tree. A Compose app's
  // layer tree is shallow, but a React Native tree is one ReactViewGroup per JS
  // view -- castlab draws ~110 levels deep, each with a BorderDrawable
  // background, and re-recording all of it every frame in the ART interpreter
  // is what pins that app at ~1.7s per traversal (a white window that never
  // settles).
  static auto force_record = reinterpret_cast<void (*)(int)>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_set_force_record"));
  // The RenderNode display list now records LIVE child/texture-layer boundaries
  // (hwui's tree model), and the present-root walk resolves them every frame —
  // so a settled Compose layer or an animating TextureView shows its latest
  // content with NO parent re-record. Force-record is therefore OFF for the
  // main content by default (the cache + the live walk are correct and fast);
  // ACL_FORCE_RECORD=1 reinstates the old re-record-everything path as a
  // fallback. The overlay pass still force-records (below) because a
  // Dialog/Popup is a SEPARATE composition a4l doesn't recompose, so its layers
  // must be re-recorded to pick up content produced after the initial (empty)
  // compose.
  static const bool force_record_on = [] {
    const char* v = std::getenv("ACL_FORCE_RECORD");
    return v != nullptr && *v != '\0' && v[0] != '0';
  }();
  // A transition pulse (nPulseForceRecord) forces the whole tree to re-record
  // for a few frames so a restored decor's stale content display lists refresh;
  // decrement it as each pulse frame is drawn.
  const int fr_pulse = g_force_record_pulse.load(std::memory_order_relaxed);
  if (force_record != nullptr)
    force_record((force_record_on || fr_pulse > 0) ? 1 : 0);
  if (fr_pulse > 0)
    g_force_record_pulse.store(fr_pulse - 1, std::memory_order_relaxed);
  // Damage/dirty MEASUREMENT (native, no behavior change): the scene-generation
  // counter is bumped in graphics_jni whenever a RenderNode property, a
  // re-record, or a produced texture changes the frame. A frame whose
  // generation is unchanged since the previous frame produced identical pixels
  // — i.e. it would be SKIPPABLE by a native idle gate. ACL_DIRTY_STATS logs
  // the clean/total ratio so we can see how much a gate would actually save
  // before building it. Note: the overlay pass force-records every frame, so a
  // persistent Dialog/Popup inflates "dirty"; this measures the main-content
  // path.
  static auto scene_gen = reinterpret_cast<std::uint64_t (*)()>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_scene_generation"));
  static const bool dirty_stats = std::getenv("ACL_DIRTY_STATS") != nullptr;
  static const bool idle_gate =
      [] {  // default ON; ACL_IDLE_GATE=0 disables (visible-session validated)
        const char* v = std::getenv("ACL_IDLE_GATE");
        return v == nullptr || (*v != '\0' && v[0] != '0');
      }();
  static std::uint64_t gate_last_gen =
      ~0ull;  // sentinel: first frame always differs -> draws
  static std::uint64_t stat_total = 0, stat_skipped = 0;
  static auto last_full_draw = std::chrono::steady_clock::now();
  // A frame drawn: remember the scene generation it reflects (incl. this
  // frame's re-records) and the time, so the idle gate can skip later unchanged
  // frames until the next real change. Both present paths: the render thread's
  // returns before the end of this function, and left out it never let the
  // gate skip a frame, so a still screen was drawn at every vsync.
  const auto note_drawn = [] {
    gate_last_gen = scene_gen != nullptr ? scene_gen() : 0;
    last_full_draw = std::chrono::steady_clock::now();
  };
  const std::uint64_t gen_before = scene_gen != nullptr ? scene_gen() : 0;
  // ACL_IDLE_GATE_CHECK: draw every frame, and tell the graphics library which
  // ones the gate would have skipped. It compares what each of those rendered
  // with the frame before and logs a difference: a change the gate missed.
  // "no-views" leaves views' invalidates out of the decision, to see what
  // they catch.
  static const char* const gate_check_env = std::getenv("ACL_IDLE_GATE_CHECK");
  static const bool gate_check = gate_check_env != nullptr;
  static const bool gate_check_no_views =
      gate_check && std::strcmp(gate_check_env, "no-views") == 0;
  static auto gate_check_mark = reinterpret_cast<void (*)(int)>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_gate_check_mark"));
  const bool invalidated =
      g_view_invalidated.exchange(false, std::memory_order_relaxed) &&
      !gate_check_no_views;
  const bool scene_changed =
      (scene_gen == nullptr) || (gen_before != gate_last_gen) || invalidated;
  // Safety backstop: draw at least ~5 Hz even when unchanged, bounding
  // staleness if some rare change source is not yet instrumented (worst case
  // ~200ms, not a permanent freeze).
  const bool safety_redraw =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - last_full_draw)
          .count() >= 200;
  if (dirty_stats) {
    ++stat_total;
    if (!scene_changed && !safety_redraw)
      ++stat_skipped;
    if (stat_total % 120 == 0)
      log::i(kTag, "dirty-stats: {}/{} frames skippable ({}%)", stat_skipped,
             stat_total, stat_total ? stat_skipped * 100 / stat_total : 0);
  }
  const bool would_skip =
      idle_gate && !scene_changed && !safety_redraw && fr_pulse == 0;
  if (would_skip && !gate_check) {
    // Nothing changed since the last frame drawn: draw nothing and commit
    // nothing, so the compositor has nothing to compose again either. No frame
    // callback comes for a frame not committed, so the driver clocks the next
    // vsync itself, after every traversal, at the refresh rate.
    return;
  }
  const auto draw_t0 = std::chrono::steady_clock::now();
  // Steady-state throughput probe (ACL_FRAME_STATS): triage for whether
  // partial-redraw (damage tracking) is worth building. Every 120 DRAWN frames
  // it reports avg record time (View.draw into the display list), avg raster
  // time (gpu_end: replay + flush + copy to dma-buf), and effective drawn-fps.
  // Partial-redraw shrinks only the RASTER cost, and only when the changed area
  // is small — so if frames are record-bound or vsync-bound here, damage
  // tracking wins nothing. Immediate path only (deferred/ACL_PRESENT_RT rasters
  // on the RenderThread; record time still counts).
  static const bool frame_stats = std::getenv("ACL_FRAME_STATS") != nullptr;
  static std::uint64_t fs_n = 0, fs_record_ns = 0, fs_raster_ns = 0;
  static auto fs_window_t0 = std::chrono::steady_clock::now();
  // Deferred present (ACL_PRESENT_RT): (re)begin the present-root picture
  // recording for this frame, just before View.draw records into s->canvas.
  // No-op in the default immediate path.
  static auto begin_record = reinterpret_cast<void (*)(int, int)>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_present_begin_record"));
  if (begin_record != nullptr)
    begin_record(s->w, s->h);
  // New frame epoch: under force_record a node re-records once this frame, then
  // caches (not once per visit, which explodes exponentially). Must bump before
  // View.draw kicks the re-record traversal.
  static auto frame_tick = reinterpret_cast<void (*)()>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_frame_tick"));
  if (frame_tick != nullptr)
    frame_tick();
  if (underlays && s->m_draw_underlays != nullptr && s->canvas != nullptr) {
    env->CallStaticVoidMethod(s->hostbootstrap_cls, s->m_draw_underlays,
                              s->canvas);
    if (env->ExceptionCheck() == JNI_TRUE) {
      env->ExceptionDescribe();
      env->ExceptionClear();
    }
  }
  if (s->m_draw != nullptr && s->canvas != nullptr)
    env->CallVoidMethod(s->view, s->m_draw, s->canvas);
  if (env->ExceptionCheck() == JNI_TRUE) {
    env->ExceptionDescribe();
    env->ExceptionClear();
    if (force_record != nullptr)
      force_record(0);
    s->presenter
        ->keepalive();  // View.draw threw — keep ticking, retry next frame
    return;
  }
  // Overlay pass: composite any Dialog/PopupWindow decors
  // (WindowManagerGlobal.mViews) over the Activity in the same surface.
  // HostBootstrap owns the enumeration/measure/layout/draw.
  static jclass overlay_cls = nullptr;
  static jmethodID overlay_present = nullptr;
  if (overlay_present == nullptr) {
    if (jclass b = env->FindClass("org/acl/internal/HostBootstrap")) {
      overlay_cls = static_cast<jclass>(env->NewGlobalRef(b));
      overlay_present = env->GetStaticMethodID(
          b, "presentOverlays", "(Landroid/graphics/Canvas;II)V");
      env->DeleteLocalRef(b);
    }
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
  }
  // DIAG (ACL_OVERLAY_DIAG): the draw ops + RenderNode replays a
  // Dialog/PopupWindow overlay pass contributes this frame. Compose content
  // rides in replays (not direct ops), so both are logged; 0/0 means the decor
  // painted nothing (empty composition). Confirms overlay compositing lands.
  static const bool ov_diag = std::getenv("ACL_OVERLAY_DIAG") != nullptr;
  static auto recstats0 = reinterpret_cast<std::uint64_t (*)()>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_profile_recstats"));
  const std::uint64_t ops_pre_overlay = ov_diag && drawops ? drawops() : 0;
  const std::uint64_t rep_pre_overlay =
      ov_diag && recstats0 ? (recstats0() & 0xfffff) : 0;
  // Force-record the overlay layers only: a Dialog/Popup is a separate
  // composition a4l doesn't recompose, so its RenderNodes must re-record each
  // frame to reflect content produced after the initial (empty) compose. The
  // main content, already drawn above with caching, is unaffected.
  if (force_record != nullptr)
    force_record(1);
  if (overlay_present != nullptr && s->canvas != nullptr)
    env->CallStaticVoidMethod(overlay_cls, overlay_present, s->canvas, s->w,
                              s->h);
  if (force_record != nullptr)
    force_record(0);  // whole frame drawn; re-arm caching for the next
  // Deferred present (ACL_PRESENT_RT): finalize the present-root picture
  // (View.draw + overlays) so gpu_end can replay it onto the GPU canvas. No-op
  // in the default immediate path.
  static auto finish_record = reinterpret_cast<void (*)()>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_present_finish_record"));
  if (finish_record != nullptr)
    finish_record();
  if (env->ExceptionCheck() == JNI_TRUE) {
    env->ExceptionDescribe();
    env->ExceptionClear();
  }
  if (ov_diag) {
    const std::uint64_t d = drawops ? drawops() - ops_pre_overlay : 0;
    const std::uint64_t rep_d =
        recstats0 ? (recstats0() & 0xfffff) - rep_pre_overlay : 0;
    static int shown = 0;
    if ((d > 0 || rep_d > 0) && (shown < 8 || s->frames % 60 == 0)) {
      log::i(kTag, "overlay pass: {} draw ops, {} replays (frame {})", d, rep_d,
             s->frames);
      ++shown;
    }
  }
  static auto rnodes = reinterpret_cast<std::uint64_t (*)()>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_profile_rendernodes"));
  static auto recstats = reinterpret_cast<std::uint64_t (*)()>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_profile_recstats"));
  if (diag) {
    const std::uint64_t rs = recstats ? recstats() : 0;
    // Draw wall time separates "the tree is expensive to record" from "the loop
    // is not ticking": both look like a frozen window, and only the first is
    // a4l's re-record cost.
    const auto draw_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - draw_t0)
                             .count();
    log::i(kTag,
           "PresentDriver.nTraverse: drawn in {}ms ({} draw ops this frame, {} "
           "RenderNodes "
           "created; rec begins={} finishes={} replays={})",
           draw_ms, drawops ? drawops() - ops_before : 0, rnodes ? rnodes() : 0,
           (rs >> 40) & 0xfffff, (rs >> 20) & 0xfffff, rs & 0xfffff);
  }
  const int bufidx = s->presenter->next_buffer();
  if (bufidx < 0) {
    if (diag)
      log::w(kTag, "PresentDriver.nTraverse: no free buffer");
    s->presenter->keepalive();  // no free ping-pong buffer — keep ticking until
                                // one releases
    return;
  }
  if (gate_check && gate_check_mark != nullptr)
    gate_check_mark(would_skip ? 1 : 0);
  if (bufidx >= 0 && bufidx < static_cast<int>(s->slot_vsync_ns.size()))
    s->slot_vsync_ns[bufidx] = s->vsync_ns;
  if (s->deferred) {
    // Snapshot the just-recorded picture and hand it to the RenderThread; it
    // renders into `bufidx` (gpu_begin clear + replay + flush/copy, incl. the
    // WebView functor) while this UI thread returns and keeps the
    // Looper/Choreographer running. The result is presented next idle tick
    // above.
    static auto take_for_render = reinterpret_cast<void (*)()>(
        ::dlsym(RTLD_DEFAULT, "acl_graphics_present_take_for_render"));
    if (take_for_render != nullptr)
      take_for_render();
    if (!s->rt_bootstrapped) {
      // First frame: render synchronously and submit inline. keepalive() is a
      // no-op until a frame has been shown (last_slot_<0), so the async path
      // can't arm the vsync loop from cold — bootstrap it.
      PresentDmabuf f0{};
      if (s->swapchain_asked || s->swapchain_offered)
        s->presenter->arm_external();
      if (s->rthread->render_sync(s->w, s->h, bufidx, &f0) &&
          present_submit(s, f0, bufidx)) {
        s->rt_bootstrapped = true;
        note_drawn();
      } else if (!s->rthread->begun()) {
        stop_without_gpu();
      } else {
        s->presenter->keepalive();
      }
      return;
    }
    if (s->swapchain_asked || s->swapchain_offered)
      s->presenter->arm_external();  // before the render thread presents
    s->rthread->post(s->w, s->h, bufidx);
    note_drawn();  // the render thread draws it; presented at a later tick
    // The RT presents async: keep the vsync loop ticking, so that a later tick
    // picks up the completed frame. The frame submitted above has asked for
    // the next tick already, unless a driver's swapchain or EGL committed it.
    bool driver_commits = s->swapchain_asked || s->swapchain_offered;
#if ACL_HAVE_GL
    driver_commits = driver_commits || s->egl_blit != nullptr;
#endif
    if (!submitted || driver_commits)
      s->presenter->keepalive();
    return;
  }
  const auto raster_t0 =
      std::chrono::steady_clock::now();  // record done; GPU raster begins
  PresentDmabuf f{};
  if (s->swapchain_asked || s->swapchain_offered)
    s->presenter->arm_external();
  if (!s->gpu_end(
          bufidx,
          &f)) {  // immediate: replay-less flush/copy inline on this thread
    if (diag)
      log::w(kTag, "PresentDriver.nTraverse: gpu_end failed");
    s->presenter
        ->keepalive();  // GPU end-frame failed — keep ticking, retry next frame
    return;
  }
  if (frame_stats) {
    const auto now = std::chrono::steady_clock::now();
    fs_record_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                        raster_t0 - draw_t0)
                        .count();
    fs_raster_ns +=
        std::chrono::duration_cast<std::chrono::nanoseconds>(now - raster_t0)
            .count();
    if (++fs_n % 120 == 0) {
      const double win_ms =
          std::chrono::duration_cast<std::chrono::microseconds>(now -
                                                                fs_window_t0)
              .count() /
          1000.0;
      log::i(kTag,
             "frame-stats: {} drawn frames, record {:.2f}ms raster {:.2f}ms "
             "avg, {:.1f} fps (drawn)",
             fs_n, fs_record_ns / 120.0 / 1e6, fs_raster_ns / 120.0 / 1e6,
             win_ms > 0 ? 120000.0 / win_ms : 0.0);
      fs_record_ns = 0;
      fs_raster_ns = 0;
      fs_window_t0 = now;
    }
  }
  if (!present_submit(s, f, bufidx))
    s->presenter->keepalive();  // submit failed (buffer build) — keep the vsync
                                // loop ticking
  note_drawn();
}
void JNICALL PresentDriver_nClose(JNIEnv* env, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s == nullptr)
    return;
  if (s->rthread) {
    s->rthread->stop();
    s->rthread.reset();
  }  // join the GPU thread before teardown
#if ACL_HAVE_GL
  // The EGL window's buffers are objects on the presenter's connection: they
  // go while it is still open.
  s->egl_blit.reset();
#endif
  end_plane_surface();
  // A decoder may still have frames to show: they go to the window under this
  // one, if there is one.
  wm::remove_video_presenter(s->presenter.get());
  s->presenter.reset();  // tears down the surface + disconnects
  if (s->view != nullptr)
    env->DeleteGlobalRef(s->view);
  if (s->canvas != nullptr)
    env->DeleteGlobalRef(s->canvas);
  if (s->root_node != nullptr)
    env->DeleteGlobalRef(s->root_node);
  if (s->motionevent_cls != nullptr)
    env->DeleteGlobalRef(s->motionevent_cls);
  if (s->keyevent_cls != nullptr)
    env->DeleteGlobalRef(s->keyevent_cls);
  delete s;
}

// Bind org.acl.internal.PresentDriver's native seam. RegisterNatives is atomic
// per class, so every signature must match; a miss leaves PresentDriver.run to
// fail fast via nOpen=0.
#if ACL_HAVE_GL
// Create the view-independent GL present session: the toplevel presenter, the
// wayland GlDevice on it, and the vsync timerfd; publish g_gl_session (display
// + wl_surface) so the app's native EGL (get_display / eglCreateWindowSurface)
// resolves. NO decor View is attached yet — input is dropped
// (present_deliver_input null-checks the class refs) until nGlOpen wires it.
// Returns nullptr on failure. MUST run on the app main thread (the get_display
// hook during the engine's onCreate GL init, or nGlOpen): the wl_display
// connection then lives on the thread runGl later dispatches it on.
PresentSession* create_gl_session_core(JavaVM* vm,
                                       int w,
                                       int h,
                                       const std::string& title,
                                       const std::string& appId) {
  // Single-process, Mesa commits a4l's wl_surface from inside this process.
  // A split child has no wl_surface: it renders into a gbm surface and sends
  // each buffer to the broker (ADR-0009 C3; split_gl_swap above).
  const bool split = wm::split_child_active();
  if (!split && !wm::wayland_available()) {
    log::i(kTag, "GL session: no Wayland compositor reachable");
    return nullptr;
  }
  auto* s = new PresentSession();
  if (const char* e = std::getenv("ACL_BACK_GESTURE");
      e != nullptr && *e == '0')
    s->back_gesture_on = false;
  s->is_gl = true;
  s->vm = vm;
  s->w = w;
  s->h = h;
  s->deliver_vsync = reinterpret_cast<void (*)(JNIEnv*, jlong)>(
      ::dlsym(RTLD_DEFAULT, "acl_deliver_vsync"));
  const wm::InputCallback input = [s](const wm::InputEvent& ev) {
    present_deliver_input(s, ev);
  };
  s->presenter = wm::presenter_open(w, h, title.empty() ? "acl" : title,
                                    appId.empty() ? "org.acl.app" : appId,
                                    input, /*want_ime=*/true);
  if (!s->presenter) {
    log::w(kTag, "GL session: presenter_open failed");
    delete s;
    return nullptr;
  }
  s->presenter->wait_configured(
      2000);  // GL device is built on the configured toplevel surface
  std::string err;
  auto dev =
      split ? gfx::GlDevice::CreateGbm(&err)
            : gfx::GlDevice::CreateWayland(s->presenter->gl_display(), &err);
  if (!dev) {
    log::w(kTag, "GL session: {} failed: {}",
           split ? "CreateGbm" : "CreateWayland", err);
    end_plane_surface();
    s->presenter.reset();
    delete s;
    return nullptr;
  }
  {
    std::lock_guard<std::mutex> lk(g_gl_session.mtx);
    g_gl_session.device = std::move(dev);
    g_gl_session.wl_surface = split ? nullptr : s->presenter->gl_surface();
    g_gl_session.split = split;
    g_gl_session.split_presenter = split ? s->presenter.get() : nullptr;
    g_gl_session.split_modifiers =
        split ? s->presenter->modifiers() : std::vector<std::uint64_t>{};
    g_gl_session.w = w;
    g_gl_session.h = h;
    g_gl_session.published();
  }
  g_gl_session.cv.notify_all();
  s->vsync_fd = ::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
  if (s->vsync_fd >= 0) {
    itimerspec its{};
    its.it_value.tv_nsec = 16'666'666;
    its.it_interval.tv_nsec = 16'666'666;  // 60 Hz
    ::timerfd_settime(s->vsync_fd, 0, &its, nullptr);
  }
  if (split)
    log::i(kTag,
           "GL session: gbm device, frames go to the broker ({}x{}, {}, {} "
           "modifier(s))",
           w, h, g_gl_session.device->renderer(),
           g_gl_session.split_modifiers.size());
  else
    log::i(kTag, "GL session: device on acl's toplevel wl_surface ({}x{}, {})",
           w, h, g_gl_session.device->renderer());
  return s;
}

// Attach the decor View + input class refs to a GL session (fresh or adopted),
// inject the Surface into the SurfaceView so the engine binds its onscreen EGL,
// and lay out the decor for hit-testing. The presenter/device/vsync-fd already
// exist (create_gl_session_core); this is the View-dependent half of nGlOpen,
// run once the decor exists (post-onCreate).
void attach_view_to_gl_session(JNIEnv* env,
                               PresentSession* s,
                               jobject view,
                               int w,
                               int h) {
  s->view = env->NewGlobalRef(view);
  if (jclass vc = env->GetObjectClass(view)) {
    s->m_measure = env->GetMethodID(vc, "measure", "(II)V");
    s->m_layout = env->GetMethodID(vc, "layout", "(IIII)V");
    s->dispatch_touch = env->GetMethodID(vc, "dispatchTouchEvent",
                                         "(Landroid/view/MotionEvent;)Z");
    s->dispatch_key =
        env->GetMethodID(vc, "dispatchKeyEvent", "(Landroid/view/KeyEvent;)Z");
    env->DeleteLocalRef(vc);
  }
  if (jclass hb = env->FindClass("org/acl/internal/HostBootstrap")) {
    s->hostbootstrap_cls = static_cast<jclass>(env->NewGlobalRef(hb));
    s->m_tree_observer = env->GetStaticMethodID(hb, "dispatchTreeObserver",
                                                "(Landroid/view/View;Z)Z");
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    s->route_overlay_touch = env->GetStaticMethodID(
        hb, "routeOverlayTouch", "(Landroid/view/MotionEvent;)Z");
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    s->key_window =
        env->GetStaticMethodID(hb, "keyWindow", "()Landroid/view/View;");
    env->DeleteLocalRef(hb);
  }
  if (env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();
  if (jclass mecls = env->FindClass("android/view/MotionEvent")) {
    s->me_obtain = env->GetStaticMethodID(mecls, "obtain",
                                          "(JJIFFI)Landroid/view/MotionEvent;");
    s->me_recycle = env->GetMethodID(mecls, "recycle", "()V");
    s->me_set_source = env->GetMethodID(mecls, "setSource", "(I)V");
    if (env->ExceptionCheck() == JNI_TRUE) {
      env->ExceptionClear();
      s->me_set_source = nullptr;
    }
    s->motionevent_cls = static_cast<jclass>(env->NewGlobalRef(mecls));
    env->DeleteLocalRef(mecls);
  } else {
    env->ExceptionClear();
  }
  if (jclass kecls = env->FindClass("android/view/KeyEvent")) {
    s->ke_obtain = env->GetMethodID(kecls, "<init>", "(II)V");
    s->ke_obtain_meta = env->GetMethodID(
        kecls, "<init>", "(JJIIII)V");  // +metaState (Shift+Arrow select)
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    s->keyevent_cls = static_cast<jclass>(env->NewGlobalRef(kecls));
    env->DeleteLocalRef(kecls);
  } else {
    env->ExceptionClear();
  }
  if (env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();

  // Inject the Surface into the SurfaceView (HostBootstrap.injectGlSurface) so
  // its holder's surfaceCreated fires and Flutter's engine binds its native EGL
  // to it; lay out the decor so pointer events hit-test down to the
  // SurfaceView.
  if (jclass hb = env->FindClass("org/acl/internal/HostBootstrap")) {
    if (jmethodID m = env->GetStaticMethodID(hb, "injectGlSurface",
                                             "(Landroid/view/View;II)V"))
      env->CallStaticVoidMethod(hb, m, view, w, h);
    env->DeleteLocalRef(hb);
  }
  if (env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();
  if (s->m_measure != nullptr && s->m_layout != nullptr) {
    const jint mask = 0x3 << 30;  // MeasureSpec.EXACTLY(size)
    env->CallVoidMethod(view, s->m_measure, (w & ~mask) | (1 << 30),
                        (h & ~mask) | (1 << 30));
    layout_window(env, s, view, w, h);
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
  }
  // Switch vsync from self-clocked (immediate) to DELIVERED: scheduleVsync only
  // marks a request pending, and our timerfd tick delivers it at the
  // wp_presentation-aligned frame_time_ns.
  if (auto set_imm = reinterpret_cast<void (*)(int)>(
          ::dlsym(RTLD_DEFAULT, "acl_vsync_set_immediate")))
    set_imm(0);
  log::i(
      kTag,
      "nGlOpen: {}x{} GL present ready (looper-driven, wp_presentation vsync)",
      w, h);
}
#endif

// ── GL present (Flutter / SurfaceView): Looper-driven, but Mesa renders +
// commits the toplevel ── Same Looper model as nOpen (reuses
// nFd/nDispatch/nRepeatFd/nDispatchRepeat) but with NO Skia presenter and NO
// nTraverse: a4l builds the GL device on the toplevel wl_surface, injects the
// SurfaceView's Surface (Flutter's raster thread renders + eglSwapBuffers
// there), and clocks the real Choreographer's vsync from a timerfd — each tick
// armed with wp_presentation feedback so frame_time_ns() tracks Mesa's commits
// (the wp_presentation clock, delivered via acl_deliver_vsync). If the engine's
// on-main-thread GL init already created the session (get_display hook), ADOPT
// it here instead of opening a second presenter.
// A run with no window is about to make an Activity and open a window for it,
// or did not come to it after all. An engine asks for its display while the
// Activity is made (Flutter's does, in onCreate): from here on it gets the
// window's, as in a run that starts with one. Given the offscreen device's, it
// has a config of that display, and no window surface can be made with it.
void JNICALL PresentDriver_nWindowComing(JNIEnv*, jclass, jboolean coming) {
  // A dialog about the app waits for the window, to be attached to it.
  if (coming == JNI_TRUE)
    wm::shown_window().expect();
  else
    wm::shown_window().not_expected();
#if ACL_HAVE_GL
  {
    std::lock_guard<std::mutex> lk(g_gl_session.mtx);
    if (!g_gl_session.no_window || g_gl_session.ready)
      return;
    g_gl_session.no_gl_session =
        coming == JNI_FALSE || g_gl_session.views_with_engine;
  }
  g_gl_session.cv.notify_all();
#endif
}

jboolean JNICALL PresentDriver_nViewsWithEngine(JNIEnv*, jclass) {
#if ACL_HAVE_GL
  std::lock_guard<std::mutex> lk(g_gl_session.mtx);
  return g_gl_session.views_with_engine ? JNI_TRUE : JNI_FALSE;
#else
  return JNI_FALSE;
#endif
}

jlong JNICALL PresentDriver_nGlOpen(JNIEnv* env,
                                    jclass,
                                    jobject view,
                                    jint w,
                                    jint h,
                                    jstring title,
                                    jstring appId) {
#if ACL_HAVE_GL
  log::i(
      kTag,
      "nGlOpen: entry ({}x{}) — backing a SurfaceView with an acl GL session",
      w, h);
  if (!wm::wayland_available()) {
    log::i(kTag, "nGlOpen: no Wayland compositor reachable");
    return 0;
  }
  // Adopt a session the get_display hook pre-created during the engine's
  // onCreate GL init, if any.
  PresentSession* pending = nullptr;
  {
    std::lock_guard<std::mutex> lk(g_pending_gl_mtx);
    pending = g_pending_gl_session;
    g_pending_gl_session = nullptr;
  }
  if (pending != nullptr) {
    log::i(kTag,
           "nGlOpen: adopting pre-created GL session (built during the "
           "engine's GL init)");
    PresentSession* s = pending;
    attach_view_to_gl_session(env, s, view, w, h);
    take_first_size(env, s);
    return reinterpret_cast<jlong>(s);
  }
  // No pre-created session (e.g. an app whose GL init did not call get_display
  // before nGlOpen, or a GLSurfaceView app): build it now, then attach the
  // decor.
  auto to_utf8 = [&](jstring js) -> std::string {
    if (js == nullptr)
      return {};
    const char* c = env->GetStringUTFChars(js, nullptr);
    std::string out(c != nullptr ? c : "");
    if (c != nullptr)
      env->ReleaseStringUTFChars(js, c);
    return out;
  };
  JavaVM* vm = nullptr;
  env->GetJavaVM(&vm);
  PresentSession* s =
      create_gl_session_core(vm, w, h, to_utf8(title), to_utf8(appId));
  if (s == nullptr) {
    log::w(kTag, "nGlOpen: GL session create failed");
    return 0;
  }
  attach_view_to_gl_session(env, s, view, w, h);
  take_first_size(env, s);
  return reinterpret_cast<jlong>(s);
#else
  (void)env;
  (void)view;
  (void)w;
  (void)h;
  (void)title;
  (void)appId;
  return 0;
#endif
}

jint JNICALL PresentDriver_nGlVsyncFd(JNIEnv*, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  return s != nullptr ? s->vsync_fd : -1;
}
// Drain the timerfd, arm wp_presentation feedback for Mesa's next commit, and
// tick the Choreographer.
void JNICALL PresentDriver_nGlVsync(JNIEnv* env, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s == nullptr || !s->presenter)
    return;
  if (s->vsync_fd >= 0) {
    std::uint64_t exp = 0;
    while (::read(s->vsync_fd, &exp, sizeof(exp)) ==
           static_cast<ssize_t>(sizeof(exp))) {
    }
  }
  s->presenter->arm_present();
  if (s->deliver_vsync != nullptr)
    s->deliver_vsync(env, static_cast<jlong>(s->presenter->frame_time_ns()));
  if (std::getenv("ACL_TEST_TAP") != nullptr) {
    // A GL session counts no presented frames: its taps go by wall time.
    const std::uint64_t elapsed_ms =
        (present_now_ns() - g_proc_start_ns) / 1000000ull;
    run_test_taps(
        s, [&](long p) { return elapsed_ms >= static_cast<std::uint64_t>(p); },
        elapsed_ms, true);
  }
}
void JNICALL PresentDriver_nGlClose(JNIEnv* env, jclass, jlong sp) {
  auto* s = reinterpret_cast<PresentSession*>(sp);
  if (s == nullptr)
    return;
  {
    std::lock_guard<std::mutex> lk(g_pending_gl_mtx);
    if (g_pending_gl_session == s)
      g_pending_gl_session = nullptr;
  }
  {
    std::lock_guard<std::mutex> swapping(g_gl_session.split_swap_mtx);
    std::lock_guard<std::mutex> lk(g_gl_session.mtx);
    g_gl_session.window.reset();
    g_gl_session.device.reset();
    g_gl_session.wl_surface = nullptr;
    g_gl_session.split = false;
    g_gl_session.split_presenter = nullptr;
    g_gl_session.ready = false;
  }
  if (s->vsync_fd >= 0)
    ::close(s->vsync_fd);
  end_plane_surface();
  s->presenter.reset();
  if (s->view != nullptr)
    env->DeleteGlobalRef(s->view);
  if (s->motionevent_cls != nullptr)
    env->DeleteGlobalRef(s->motionevent_cls);
  if (s->keyevent_cls != nullptr)
    env->DeleteGlobalRef(s->keyevent_cls);
  if (s->hostbootstrap_cls != nullptr)
    env->DeleteGlobalRef(s->hostbootstrap_cls);
  delete s;
}

// Bridge the calling thread's NDK ALooper into a4l's Java Looper
// (acl::ndk::main_looper_bridge_*). Thread-scoped, no PresentSession: they act
// on the caller's looper, which in runGl is the app main thread — where
// Flutter's merged platform+UI task runner registers its frame timer.
// nGlAloopFd returns the ALooper's epoll fd for the Java MessageQueue to watch;
// nGlAloopPump drains it.
jint JNICALL PresentDriver_nGlAloopFd(JNIEnv*, jclass) {
  return static_cast<jint>(acl::ndk::main_looper_bridge_fd());
}
void JNICALL PresentDriver_nGlAloopPump(JNIEnv*, jclass) {
  acl::ndk::main_looper_bridge_pump();
}

void register_present_driver_natives(JNIEnv* env) {
  jclass c = env->FindClass("org/acl/internal/PresentDriver");
  if (c == nullptr) {
    env->ExceptionClear();
    return;
  }
  if (g_present_driver_cls == nullptr)
    g_present_driver_cls = static_cast<jclass>(env->NewGlobalRef(c));
  const JNINativeMethod m[] = {
      {const_cast<char*>("nGlOpen"),
       const_cast<char*>(
           "(Landroid/view/View;IILjava/lang/String;Ljava/lang/String;)J"),
       reinterpret_cast<void*>(PresentDriver_nGlOpen)},
      {const_cast<char*>("nWindowComing"), const_cast<char*>("(Z)V"),
       reinterpret_cast<void*>(PresentDriver_nWindowComing)},
      {const_cast<char*>("nViewsWithEngine"), const_cast<char*>("()Z"),
       reinterpret_cast<void*>(PresentDriver_nViewsWithEngine)},
      {const_cast<char*>("nGlAloopFd"), const_cast<char*>("()I"),
       reinterpret_cast<void*>(PresentDriver_nGlAloopFd)},
      {const_cast<char*>("nGlAloopPump"), const_cast<char*>("()V"),
       reinterpret_cast<void*>(PresentDriver_nGlAloopPump)},
      {const_cast<char*>("nGlVsyncFd"), const_cast<char*>("(J)I"),
       reinterpret_cast<void*>(PresentDriver_nGlVsyncFd)},
      {const_cast<char*>("nGlVsync"), const_cast<char*>("(J)V"),
       reinterpret_cast<void*>(PresentDriver_nGlVsync)},
      {const_cast<char*>("nGlClose"), const_cast<char*>("(J)V"),
       reinterpret_cast<void*>(PresentDriver_nGlClose)},
      {const_cast<char*>("nOpen"),
       const_cast<char*>(
           "(Landroid/view/View;IILjava/lang/String;Ljava/lang/String;)J"),
       reinterpret_cast<void*>(PresentDriver_nOpen)},
      {const_cast<char*>("nFd"), const_cast<char*>("(J)I"),
       reinterpret_cast<void*>(PresentDriver_nFd)},
      {const_cast<char*>("nHideWindow"), const_cast<char*>("(J)Z"),
       reinterpret_cast<void*>(PresentDriver_nHideWindow)},
      {const_cast<char*>("nShowWindow"), const_cast<char*>("(J)Z"),
       reinterpret_cast<void*>(PresentDriver_nShowWindow)},
      {const_cast<char*>("nAskImeAgain"), const_cast<char*>("(JZ)V"),
       reinterpret_cast<void*>(PresentDriver_nAskImeAgain)},
      {const_cast<char*>("nSetImeVisible"), const_cast<char*>("(JZ)V"),
       reinterpret_cast<void*>(PresentDriver_nSetImeVisible)},
      {const_cast<char*>("nSetImeType"), const_cast<char*>("(JI)V"),
       reinterpret_cast<void*>(PresentDriver_nSetImeType)},
      {const_cast<char*>("nSetOrientation"), const_cast<char*>("(JI)V"),
       reinterpret_cast<void*>(PresentDriver_nSetOrientation)},
      {const_cast<char*>("nSetFullscreen"), const_cast<char*>("(JZ)V"),
       reinterpret_cast<void*>(PresentDriver_nSetFullscreen)},
      {const_cast<char*>("nSetKeepScreenOn"), const_cast<char*>("(JZ)V"),
       reinterpret_cast<void*>(PresentDriver_nSetKeepScreenOn)},
      {const_cast<char*>("nSetClipboard"),
       const_cast<char*>("(JLjava/lang/String;)V"),
       reinterpret_cast<void*>(PresentDriver_nSetClipboard)},
      {const_cast<char*>("nSetContentView"),
       const_cast<char*>("(JLandroid/view/View;Z)V"),
       reinterpret_cast<void*>(PresentDriver_nSetContentView)},
      {const_cast<char*>("nRepeatFd"), const_cast<char*>("(J)I"),
       reinterpret_cast<void*>(PresentDriver_nRepeatFd)},
      {const_cast<char*>("nDispatch"), const_cast<char*>("(J)Z"),
       reinterpret_cast<void*>(PresentDriver_nDispatch)},
      {const_cast<char*>("nInputFrame"), const_cast<char*>("(J)V"),
       reinterpret_cast<void*>(PresentDriver_nInputFrame)},
      {const_cast<char*>("nDispatchRepeat"), const_cast<char*>("(J)V"),
       reinterpret_cast<void*>(PresentDriver_nDispatchRepeat)},
      {const_cast<char*>("nSetVsyncDelivered"), const_cast<char*>("(J)V"),
       reinterpret_cast<void*>(PresentDriver_nSetVsyncDelivered)},
      {const_cast<char*>("nMaybeDeliverVsync"), const_cast<char*>("(J)J"),
       reinterpret_cast<void*>(PresentDriver_nMaybeDeliverVsync)},
      {const_cast<char*>("nTestTaps"), const_cast<char*>("(J)J"),
       reinterpret_cast<void*>(PresentDriver_nTestTaps)},
      {const_cast<char*>("nTraverse"), const_cast<char*>("(J)V"),
       reinterpret_cast<void*>(PresentDriver_nTraverse)},
      {const_cast<char*>("nViewInvalidated"), const_cast<char*>("()V"),
       reinterpret_cast<void*>(PresentDriver_nViewInvalidated)},
      {const_cast<char*>("nMakeVideoSurface"), const_cast<char*>("(JIIJ)J"),
       reinterpret_cast<void*>(PresentDriver_nMakeVideoSurface)},
      {const_cast<char*>("nPlaneSurfaceGone"), const_cast<char*>("(J)V"),
       reinterpret_cast<void*>(PresentDriver_nPlaneSurfaceGone)},
      {const_cast<char*>("nSetVideoBounds"), const_cast<char*>("(JIIII)V"),
       reinterpret_cast<void*>(PresentDriver_nSetVideoBounds)},
      {const_cast<char*>("nSetGlPlane"), const_cast<char*>("(JIIIIZZ)V"),
       reinterpret_cast<void*>(PresentDriver_nSetGlPlane)},
      {const_cast<char*>("nFrameDoneFd"), const_cast<char*>("(J)I"),
       reinterpret_cast<void*>(PresentDriver_nFrameDoneFd)},
      {const_cast<char*>("nFrameDone"), const_cast<char*>("(J)Z"),
       reinterpret_cast<void*>(PresentDriver_nFrameDone)},
      {const_cast<char*>("nVideoWakeFd"), const_cast<char*>("(J)I"),
       reinterpret_cast<void*>(PresentDriver_nVideoWakeFd)},
      {const_cast<char*>("nPumpVideo"), const_cast<char*>("(J)Z"),
       reinterpret_cast<void*>(PresentDriver_nPumpVideo)},
      {const_cast<char*>("nSetVideoPunchHole"), const_cast<char*>("(JJZ)V"),
       reinterpret_cast<void*>(PresentDriver_nSetVideoPunchHole)},
      {const_cast<char*>("nPulseForceRecord"), const_cast<char*>("(JI)V"),
       reinterpret_cast<void*>(PresentDriver_nPulseForceRecord)},
      {const_cast<char*>("nClose"), const_cast<char*>("(J)V"),
       reinterpret_cast<void*>(PresentDriver_nClose)},
  };
  if (env->RegisterNatives(c, m, sizeof(m) / sizeof(m[0])) != JNI_OK) {
    log::w(kTag, "PresentDriver: RegisterNatives failed");
    env->ExceptionClear();
  } else {
    log::i(kTag,
           "PresentDriver native seam registered (looper-driven present)");
  }
  env->DeleteLocalRef(c);
}
#endif  // ACL_HAVE_VULKAN && ACL_HAVE_WCS

#if ACL_PROFILE_AUTOMOTIVE
// The composition-root audio route for the media bridge: renders the
// now-playing track to acl::audio -> PipeWire. The demo MediaBrowserService
// publishes no PCM stream (real apps feed decoded PCM via AudioTrack, which
// already routes to acl::audio), so this plays a short representative tone —
// audible with ACL_AUDIO=pipewire, silent/deterministic with ACL_AUDIO=null.
class ToneAudioRoute : public hosts::media::AudioRoute {
 public:
  std::uint64_t play(const hosts::media::NowPlaying& now) override {
    audio::ToneSpec spec;
    spec.seconds = 0.4;
    spec.freq_hz =
        now.state == hosts::media::Playback::Playing ? 523 : 440;  // C5/A4
    return audio::play_tone(spec);
  }
};
#endif

std::string join(const std::vector<std::string>& parts, char sep) {
  std::string out;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i)
      out.push_back(sep);
    out += parts[i];
  }
  return out;
}

// Convert a dotted or slashed class name to the slashed JNI form.
std::string to_jni_name(std::string_view name) {
  std::string out(name);
  for (char& c : out) {
    if (c == '.')
      c = '/';
  }
  return out;
}

// Base for the two JNI-Invocation-API backends. Both embed a Java runtime via
// JNI_CreateJavaVM and drive it through identical JNI (call_static_main, the
// Activity/media/CAL lifecycles, the present path). Subclasses differ ONLY in
// create_java_vm(): JvmVm links HotSpot's JNI_CreateJavaVM (ADR-0001 fallback);
// ArtVm dlopens a host ART build's libart.so and loads DEX natively (the
// ADR-0001 target). Everything below create_java_vm() is runtime-agnostic and
// shared.
class JniVm : public Vm {
 public:
  JniVm(Backend backend, VmConfig config)
      : Vm(backend), config_(std::move(config)) {
    if (config_.present)
      wm::shown_window().expect();
  }

  ~JniVm() override { shutdown(); }

  Error start() override {
    if (jvm_ != nullptr)
      return Error::ok();
    JNIEnv* env = nullptr;
    if (Error e = create_java_vm(env))
      return e;
    env_ = env;
    // ArtVm ignores config_.boot_classpath (it is .class/.jar; ART needs DEX —
    // see create_java_vm), so do not print it as if ART were booting with it.
    if (backend() == Backend::Art)
      log::i(kTag, "{} started: classpath=[{}]", backend_name(backend()),
             join(config_.classpath, ':'));
    else
      log::i(kTag, "{} started: boot=[{}] classpath=[{}]",
             backend_name(backend()), join(config_.boot_classpath, ':'),
             join(config_.classpath, ':'));
    // Bind the android.* native methods on the classpath.
    register_natives(env_);
    return Error::ok();
  }

 protected:
  // Create and configure the underlying VM, returning its main-thread JNIEnv
  // and setting jvm_. Implemented per backend.
  virtual Error create_java_vm(JNIEnv*& env) = 0;

  // Bind the android.* native methods. Default: a4l's C++ framework natives
  // (the shim floor). ArtVm can instead register the real framework natives
  // from a host libandroid_runtime (ADR-0008) — the two are alternatives, not
  // stacked (a4l's shims target the shim classes and would mis-bind against the
  // real framework).
  virtual void register_natives(JNIEnv* env) {
    register_framework_natives(env);
  }

 public:
  Error call_static_main(std::string_view main_class,
                         const std::vector<std::string>& args) override {
    if (env_ == nullptr) {
      return Error::of(Status::NotStarted, "call_static_main before start()");
    }

    const std::string jni_name = to_jni_name(main_class);
    jclass cls = env_->FindClass(jni_name.c_str());
    if (cls == nullptr) {
      clear_exception();
      return Error::of(Status::NotFound,
                       "class not found: " + std::string(main_class));
    }
    jmethodID mid =
        env_->GetStaticMethodID(cls, "main", "([Ljava/lang/String;)V");
    if (mid == nullptr) {
      clear_exception();
      env_->DeleteLocalRef(cls);
      return Error::of(Status::NotFound, "no static void main(String[]) in " +
                                             std::string(main_class));
    }

    jobjectArray jargs = make_string_array(args);
    if (jargs == nullptr) {
      env_->DeleteLocalRef(cls);
      return Error::of(Status::RuntimeError, "failed to build String[] args");
    }

    env_->CallStaticVoidMethod(cls, mid, jargs);
    Error result = Error::ok();
    if (env_->ExceptionCheck() == JNI_TRUE) {
      env_->ExceptionDescribe();  // prints the stack trace to stderr
      env_->ExceptionClear();
      result = Error::of(
          Status::RuntimeError,
          "uncaught exception in " + std::string(main_class) + ".main");
    }
    env_->DeleteLocalRef(jargs);
    env_->DeleteLocalRef(cls);
    return result;
  }

  Error call_activity_lifecycle(std::string_view activity_class) override {
    if (env_ == nullptr) {
      return Error::of(Status::NotStarted,
                       "call_activity_lifecycle before start()");
    }
    const std::string name = to_jni_name(activity_class);
    seed_display();
    jclass cls = env_->FindClass(name.c_str());
    jobject activity = nullptr;
    if (cls == nullptr) {
      // The app may be what makes it loadable: Facebook's Application adds the
      // dex files most of the app is in.
      clear_exception();
      ensure_application();
      activity = activity_by_name(activity_class);
      if (activity == nullptr)
        return class_load_error("class", activity_class);
      cls = env_->GetObjectClass(activity);
    }
    // Only drive the lifecycle for real Activity subclasses; otherwise the
    // caller falls back to a static main() (self-contained apps).
    jclass activity_cls = env_->FindClass("android/app/Activity");
    if (activity_cls == nullptr ||
        env_->IsAssignableFrom(cls, activity_cls) != JNI_TRUE) {
      clear_exception();
      env_->DeleteLocalRef(cls);
      if (activity_cls != nullptr)
        env_->DeleteLocalRef(activity_cls);
      return Error::of(
          Status::NotApplicable,
          std::string(activity_class) + " is not an android.app.Activity");
    }

    // Run the Application BEFORE instantiating the launcher Activity (Android
    // order): the Activity's constructor / field initializers may read app
    // state the Application sets (Telegram's LaunchActivity ctor reads
    // ApplicationLoader.applicationContext).
    ensure_application();
    Error result = Error::ok();
    // Made through the app's AppComponentFactory, as Android makes it, where
    // the app names one (HostBootstrap.instantiateActivity); directly where
    // it names none or the framework has no such call.
    jclass boot = activity == nullptr
                      ? env_->FindClass("org/acl/internal/HostBootstrap")
                      : nullptr;
    if (boot != nullptr) {
      if (jmethodID make = env_->GetStaticMethodID(
              boot, "instantiateActivity",
              "(Ljava/lang/Class;Landroid/content/Intent;)Landroid/app/"
              "Activity;"))
        activity = env_->CallStaticObjectMethod(boot, make, cls, nullptr);
      env_->DeleteLocalRef(boot);
    }
    if (activity == nullptr) {
      clear_exception();
      jmethodID ctor = env_->GetMethodID(cls, "<init>", "()V");
      activity = ctor != nullptr ? env_->NewObject(cls, ctor) : nullptr;
    }
    if (activity == nullptr) {
      result =
          fail_with_exception("instantiate " + std::string(activity_class));
    } else {
      log::i(kTag, "launching Activity {}", activity_class);
      attach_app_context(
          activity);  // host ART: give the Activity a real app Context
      log_context(activity);
      // onCreate(null) -> onStart() -> onPostCreate(null) -> onResume() ->
      // onPostResume(), the order Activity.performCreate/Start/Resume and
      // ActivityThread give. androidx FragmentActivity resumes its fragments
      // from onPostResume. Each of onCreate, onStart and onResume has the
      // ActivityLifecycleCallbacks that performCreate/Start/Resume run before
      // and after it (activity_callbacks).
      activity_callbacks(activity, "onCreate", false);
      result = call_lifecycle(cls, activity, "onCreate",
                              "(Landroid/os/Bundle;)V", true);
      if (result.is_ok()) {
        activity_callbacks(activity, "onCreate", true);
        probe_managers(activity);
      }
      // A screen that only starts another and finishes goes no further than
      // that (HostBootstrap.launchGoesOn). What it started is put on screen
      // below.
      const bool start = result.is_ok() && launch_goes_on(activity);
      if (start) {
        activity_callbacks(activity, "onStart", false);
        result = call_lifecycle(cls, activity, "onStart", "()V", false);
      }
      if (start && result.is_ok()) {
        activity_callbacks(activity, "onStart", true);
        result = call_lifecycle(cls, activity, "onPostCreate",
                                "(Landroid/os/Bundle;)V", true);
      }
      const bool resume = start && result.is_ok() && launch_goes_on(activity);
      if (resume) {
        activity_callbacks(activity, "onResume", false);
        result = call_lifecycle(cls, activity, "onResume", "()V", false);
      }
      if (resume && result.is_ok()) {
        // The framework's fragments are resumed before it.
        activity_callbacks(activity, "onPostResume", false);
        result = call_lifecycle(cls, activity, "onPostResume", "()V", false);
      }
      if (resume && result.is_ok())
        activity_callbacks(activity, "onResume", true);
      // An androidx ComponentActivity's Lifecycle reaches RESUMED on those
      // callbacks. One they did not move is moved here, so that Compose content
      // waiting on it (LaunchedEffect / collectAsStateWithLifecycle /
      // ViewModels) composes. Best-effort; ignore if HostBootstrap/androidx is
      // absent.
      if (resume && result.is_ok()) {
        if (jclass boot = env_->FindClass("org/acl/internal/HostBootstrap")) {
          if (jmethodID er = env_->GetStaticMethodID(boot, "ensureResumed",
                                                     "(Ljava/lang/Object;)V"))
            env_->CallStaticVoidMethod(boot, er, activity);
          env_->DeleteLocalRef(boot);
        }
        clear_exception();
      }
      if (result.is_ok())
        render_content_view(activity);
      env_->DeleteLocalRef(activity);
    }
    env_->DeleteLocalRef(activity_cls);
    env_->DeleteLocalRef(cls);
    return result;
  }

  // The Activity `name`, made by the app's AppComponentFactory, or null with
  // the exception pending. Null without one where HostBootstrap is absent.
  jobject activity_by_name(std::string_view name) {
    jobject activity = nullptr;
    if (jclass boot = env_->FindClass("org/acl/internal/HostBootstrap")) {
      if (jmethodID m = env_->GetStaticMethodID(
              boot, "instantiateActivity",
              "(Ljava/lang/String;)Landroid/app/Activity;")) {
        jstring n = env_->NewStringUTF(std::string(name).c_str());
        activity = env_->CallStaticObjectMethod(boot, m, n);
        env_->DeleteLocalRef(n);
      }
      env_->DeleteLocalRef(boot);
    }
    return activity;
  }

  void seed_display() {
    // Seed android.view.Display from the compositor's wl_output before
    // onCreate, so the app's early getWindowManager()/getDefaultDisplay()
    // metrics are real. A throwaway connection; a no-op when not presenting or
    // no compositor is reachable.
    if (config_.present) {
      int dw = 0, dh = 0, dscale = 120;
      if (wm::query_display(dw, dh, dscale)) {
        fit_display(&dw, &dh, &dscale);
        svc::window().set_display(dw, dh, dscale);
        // The window is drawn at the same scale the density says.
        wm::set_display_scale(svc::window().scale_120());
        log::i(kTag, "display from wl_output: {}x{} scale {:.2f} ({} dpi)", dw,
               dh, dscale / 120.0, svc::window().density_dpi());
      }
    }
  }

  // Run the app's Application (its onCreate) once, BEFORE the launcher Activity
  // is instantiated — the documented Android order. An Activity constructor /
  // field initializer can read state the Application sets, e.g. Telegram's
  // LaunchActivity ctor builds a PiP controller that reads
  // ApplicationLoader.applicationContext (set by
  // ApplicationLoaderImpl.onCreate) via getSharedPreferences — a null context
  // there NPEs the instantiation. Also pushes the theme + display +
  // color-scheme the app Resources need. Idempotent (createApplication runs
  // once).
  void ensure_application() {
    // The display a4l advertises. Native code is told it whether or not the
    // host layer is there to tell Java (AConfiguration in libandroid.so).
    jint dw = static_cast<jint>(svc::window().display_width());
    jint dh = static_cast<jint>(svc::window().display_height());
    const jint ddpi = static_cast<jint>(acl_density_dpi());
    // ACL_DISPLAY_SIZE=WxH overrides the advertised display (hence the
    // window/surface) size — the app measures its content view to this, so
    // the whole WebView/present path runs at WxH instead of fullscreen
    // (small-window / automotive cases, and reduced-size testing). e.g.
    // 640x480. NB: this does NOT speed up a network-bound WebView (map-tile
    // zoom latency is Blink fetch time, measured independent of surface
    // area), only the per-frame pixel/raster cost.
    if (const char* e = std::getenv("ACL_DISPLAY_SIZE");
        e != nullptr && *e != '\0') {
      int ew = 0, eh = 0;
      if (std::sscanf(e, "%dx%d", &ew, &eh) == 2 && ew > 0 && eh > 0) {
        log::i(kTag, "ACL_DISPLAY_SIZE override: {}x{} (was {}x{})", ew, eh, dw,
               dh);
        dw = ew;
        dh = eh;
      } else {
        log::w(kTag,
               "ACL_DISPLAY_SIZE ignored (expected WxH, e.g. 640x480): '{}'",
               e);
      }
    }
    acl::ndk::set_display_config(dw, dh, ddpi);
    jclass boot = env_->FindClass("org/acl/internal/HostBootstrap");
    if (boot == nullptr) {
      clear_exception();
      return;
    }
    if (jmethodID m = env_->GetStaticMethodID(boot, "setAppTheme", "(I)V"))
      env_->CallStaticVoidMethod(boot, m,
                                 static_cast<jint>(config_.application_theme));
    clear_exception();
    if (jmethodID m = env_->GetStaticMethodID(boot, "setDisplay", "(III)V"))
      env_->CallStaticVoidMethod(boot, m, dw, dh, ddpi);
    clear_exception();
    if (jmethodID m = env_->GetStaticMethodID(boot, "setColorScheme", "(I)V")) {
      const int scheme = acl::appearance::query_color_scheme();
      env_->CallStaticVoidMethod(boot, m, static_cast<jint>(scheme));
      acl::ndk::set_color_scheme_config(scheme);
    }
    clear_exception();
    if (app_application_ == nullptr) {
      const std::string apk =
          config_.classpath.empty() ? std::string() : config_.classpath.front();
      const char* fwres = std::getenv("ACL_ART_FRAMEWORK_RES");
      jstring j_apk = env_->NewStringUTF(apk.c_str());
      jstring j_fw = env_->NewStringUTF(fwres != nullptr ? fwres : "");
      jstring j_pkg = env_->NewStringUTF(config_.package_name.c_str());
      jstring j_app = env_->NewStringUTF(config_.application_name.c_str());
      jobject app = env_->CallStaticObjectMethod(
          boot,
          env_->GetStaticMethodID(
              boot, "createApplication",
              "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;"
              "Ljava/lang/String;)Landroid/app/Application;"),
          j_app, j_apk, j_fw, j_pkg);
      if (env_->ExceptionCheck() == JNI_TRUE) {
        env_->ExceptionDescribe();
        env_->ExceptionClear();
        log::w(kTag,
               "app Application {} onCreate hit a wall (continuing without "
               "singleton)",
               config_.application_name);
      } else if (app != nullptr) {
        app_application_ = env_->NewGlobalRef(app);
        log::i(kTag, "app Application ready: {}",
               config_.application_name.empty() ? "(default)"
                                                : config_.application_name);
      }
      if (app != nullptr)
        env_->DeleteLocalRef(app);
      env_->DeleteLocalRef(j_app);
      env_->DeleteLocalRef(j_apk);
      env_->DeleteLocalRef(j_fw);
      env_->DeleteLocalRef(j_pkg);
    }
    env_->DeleteLocalRef(boot);
  }

  // Host ART: give the Activity a real app Context (its package +
  // resources.arsc) and attach it (mBase + mActivityInfo + PhoneWindow), via
  // a4l's runtime bootstrap. No-op on the shim path (HostBootstrap absent) or
  // if the app class/resources aren't available.
  void attach_app_context(jobject activity) {
    jclass boot = env_->FindClass("org/acl/internal/HostBootstrap");
    if (boot == nullptr) {
      clear_exception();
      return;
    }
    const std::string apk =
        config_.classpath.empty() ? std::string() : config_.classpath.front();
    const char* fwres = std::getenv("ACL_ART_FRAMEWORK_RES");
    jstring j_apk = env_->NewStringUTF(apk.c_str());
    jstring j_fw = env_->NewStringUTF(fwres != nullptr ? fwres : "");
    jstring j_pkg = env_->NewStringUTF(config_.package_name.c_str());

    // The app's manifest theme, applied to the app Context (so decor/layout
    // inflation resolves framework + app theme attributes). Set before any
    // Context is built.
    if (jmethodID set_theme =
            env_->GetStaticMethodID(boot, "setAppTheme", "(I)V")) {
      env_->CallStaticVoidMethod(boot, set_theme,
                                 static_cast<jint>(config_.application_theme));
    }
    clear_exception();

    // The advertised display (svc::window(): wl_output mode + density), pushed
    // before any Context/Resources is built so android.view.Display, the
    // Resources Configuration, and the content-view measure all agree on one
    // size. Previously HostBootstrap hardcoded 1920x1080@160, which disagreed
    // with the real present surface (e.g. a 1280x1440 portrait wl_output was
    // told it was a 1920x1080 landscape display).
    if (jmethodID set_disp =
            env_->GetStaticMethodID(boot, "setDisplay", "(III)V")) {
      const jint dw = static_cast<jint>(svc::window().display_width());
      const jint dh = static_cast<jint>(svc::window().display_height());
      const jint ddpi = static_cast<jint>(acl_density_dpi());
      env_->CallStaticVoidMethod(boot, set_disp, dw, dh, ddpi);
      acl::ndk::set_display_config(dw, dh, ddpi);
    }
    clear_exception();

    // Day/night: the desktop's color-scheme preference (XDG Settings portal) →
    // Configuration.uiMode, so AppCompat FOLLOW_SYSTEM and apps pick the right
    // theme instead of always light. Best-effort; -1 (no portal) leaves the
    // light default. Must run before the Resources Configuration is built.
    if (jmethodID set_cs =
            env_->GetStaticMethodID(boot, "setColorScheme", "(I)V")) {
      const int scheme = acl::appearance::query_color_scheme();
      env_->CallStaticVoidMethod(boot, set_cs, static_cast<jint>(scheme));
      acl::ndk::set_color_scheme_config(scheme);
    }
    clear_exception();

    // The app's Application, created once (its onCreate sets the app's
    // singleton).
    if (app_application_ == nullptr) {
      jstring j_app = env_->NewStringUTF(config_.application_name.c_str());
      jobject app = env_->CallStaticObjectMethod(
          boot,
          env_->GetStaticMethodID(
              boot, "createApplication",
              "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;"
              "Ljava/lang/String;)Landroid/app/Application;"),
          j_app, j_apk, j_fw, j_pkg);
      if (env_->ExceptionCheck() == JNI_TRUE) {
        env_->ExceptionDescribe();
        env_->ExceptionClear();
        log::w(kTag,
               "app Application {} onCreate hit a wall (continuing without "
               "singleton)",
               config_.application_name);
      } else if (app != nullptr) {
        app_application_ = env_->NewGlobalRef(app);
        log::i(kTag, "app Application ready: {}",
               config_.application_name.empty() ? "(default)"
                                                : config_.application_name);
      }
      if (app != nullptr)
        env_->DeleteLocalRef(app);
      env_->DeleteLocalRef(j_app);
    }

    jobject ctx = env_->CallStaticObjectMethod(
        boot,
        env_->GetStaticMethodID(boot, "newAppContext",
                                "(Ljava/lang/String;Ljava/lang/String;Ljava/"
                                "lang/String;)Landroid/content/Context;"),
        j_apk, j_fw, j_pkg);
    if (ctx != nullptr && env_->ExceptionCheck() != JNI_TRUE) {
      env_->CallStaticVoidMethod(
          boot,
          env_->GetStaticMethodID(boot, "attachActivityContext",
                                  "(Landroid/app/Activity;Landroid/content/"
                                  "Context;Landroid/app/Application;)V"),
          activity, ctx, app_application_);
    }
    if (env_->ExceptionCheck() == JNI_TRUE) {
      env_->ExceptionDescribe();
      env_->ExceptionClear();
      log::w(kTag, "attach app context: failed (continuing)");
    } else {
      log::i(kTag, "attach app context: package={} resources bound",
             config_.package_name);
    }
    env_->DeleteLocalRef(j_apk);
    env_->DeleteLocalRef(j_fw);
    env_->DeleteLocalRef(j_pkg);
    if (ctx != nullptr)
      env_->DeleteLocalRef(ctx);
    env_->DeleteLocalRef(boot);
  }
  jobject app_application_ =
      nullptr;  // the app's Application, created once (host ART)

  // The media-browse API family a hosted service uses: the framework
  // android.service.media.MediaBrowserService, or the support-library
  // androidx.media.MediaBrowserServiceCompat (what most real Auto apps extend).
  // The methods are identical bar the package of the nested
  // BrowserRoot/Result/Description.
  struct MbsApi {
    const char* label;
    bool framework;
    std::string browser_root;  // internal name of the BrowserRoot nested class
    std::string result_cls;    // internal name of the Result nested class
    std::string media_desc;    // internal name of MediaDescription(Compat)
  };
  bool media_browser_api(jclass cls, MbsApi& api) {
    struct Cand {
      const char* base;
      const char* label;
      bool fw;
      const char* root;
      const char* res;
      const char* desc;
    };
    static const Cand cands[] = {
        {"android/service/media/MediaBrowserService", "MediaBrowserService",
         true, "android/service/media/MediaBrowserService$BrowserRoot",
         "android/service/media/MediaBrowserService$Result",
         "android/media/MediaDescription"},
        {"androidx/media/MediaBrowserServiceCompat",
         "MediaBrowserServiceCompat", false,
         "androidx/media/MediaBrowserServiceCompat$BrowserRoot",
         "androidx/media/MediaBrowserServiceCompat$Result",
         "androidx/media/MediaDescriptionCompat"},
    };
    for (const Cand& c : cands) {
      jclass base = env_->FindClass(c.base);
      if (base == nullptr) {
        clear_exception();
        continue;
      }
      const bool ok = env_->IsAssignableFrom(cls, base) == JNI_TRUE;
      env_->DeleteLocalRef(base);
      if (ok) {
        api = {c.label, c.fw, c.root, c.res, c.desc};
        return true;
      }
    }
    return false;
  }

  // org.acl.internal.MediaHost binds the service with a framework MediaBrowser
  // and browses its root. It needs the host layer and the app's Application.
  Error host_media_browser(std::string_view service_class) {
    // The service is bound as one of the app's own, so the Application runs
    // first, as it does before an Activity.
    ensure_application();
    jclass host = env_->FindClass("org/acl/internal/MediaHost");
    jmethodID fn =
        host != nullptr
            ? env_->GetStaticMethodID(host, "host",
                                      "(Ljava/lang/String;)Ljava/lang/String;")
            : nullptr;
    if (fn == nullptr) {
      clear_exception();
      if (host != nullptr)
        env_->DeleteLocalRef(host);
      return Error::of(Status::NotApplicable,
                       std::string(service_class) +
                           " is not a MediaBrowserService(Compat) by name, "
                           "and there is no host layer to bind it");
    }
    jstring name = env_->NewStringUTF(std::string(service_class).c_str());
    auto why =
        static_cast<jstring>(env_->CallStaticObjectMethod(host, fn, name));
    env_->DeleteLocalRef(name);
    env_->DeleteLocalRef(host);
    if (env_->ExceptionCheck() == JNI_TRUE)
      return fail_with_exception("host " + std::string(service_class));
    if (why == nullptr)
      return Error::ok();
    const char* c = env_->GetStringUTFChars(why, nullptr);
    std::string text = c != nullptr ? c : "?";
    if (c != nullptr)
      env_->ReleaseStringUTFChars(why, c);
    env_->DeleteLocalRef(why);
    return Error::of(Status::NotApplicable, text);
  }

  Error run_background() override {
    if (env_ == nullptr)
      return Error::of(Status::NotStarted, "run_background before start()");
#if ACL_HAVE_GL
    // What native code draws here is for another process's window
    // (runtime/remote_surface.h) or for none: its EGL is the offscreen
    // device's, not one made for a window of this run's.
    {
      std::lock_guard<std::mutex> lk(g_gl_session.mtx);
      g_gl_session.no_gl_session = g_gl_session.no_window = !g_gl_session.ready;
    }
#endif
    jclass boot = env_->FindClass("org/acl/internal/HostBootstrap");
    jmethodID run = boot != nullptr
                        ? env_->GetStaticMethodID(boot, "runBackground", "()V")
                        : nullptr;
    if (run == nullptr) {
      clear_exception();
      if (boot != nullptr)
        env_->DeleteLocalRef(boot);
      return Error::of(Status::NotApplicable,
                       "no host layer (HostBootstrap.runBackground)");
    }
    // Another app, or another process of this one, may ask it to show an
    // Activity (PresentDriver.presentFromBackground). Its Display is seeded
    // from the compositor's wl_output as an Activity run's is, before the
    // Application is made, so the app's metrics are the screen's. A no-op
    // when no compositor is reachable.
    int dw = 0, dh = 0, dscale = 120;
    if (wm::query_display(dw, dh, dscale)) {
      fit_display(&dw, &dh, &dscale);
      svc::window().set_display(dw, dh, dscale);
      wm::set_display_scale(svc::window().scale_120());
      log::i(kTag, "display from wl_output: {}x{} scale {:.2f} ({} dpi)", dw,
             dh, dscale / 120.0, svc::window().density_dpi());
    }
    // The Application first, as for an Activity; then the main Looper,
    // which runs until the app has no link (HostBootstrap.runBackground).
    ensure_application();
    log::i(kTag, "running in the background: no Activity");
    env_->CallStaticVoidMethod(boot, run);
    env_->DeleteLocalRef(boot);
    if (env_->ExceptionCheck())
      return fail_with_exception("background run");
    return Error::ok();
  }

  Error call_media_browser(std::string_view service_class) override {
    if (env_ == nullptr) {
      return Error::of(Status::NotStarted, "call_media_browser before start()");
    }
    const std::string name = to_jni_name(service_class);
    jclass cls = env_->FindClass(name.c_str());
    if (cls == nullptr)
      return class_load_error("MediaBrowserService", service_class);
    MbsApi api;
    if (!media_browser_api(cls, api)) {
      clear_exception();
      env_->DeleteLocalRef(cls);
      // Not one of the two base classes by name. R8 renames androidx's, so
      // bind the service through the framework's interface instead.
      return host_media_browser(service_class);
    }

    Error result = Error::ok();
    jmethodID ctor = env_->GetMethodID(cls, "<init>", "()V");
    jobject svc = ctor != nullptr ? env_->NewObject(cls, ctor) : nullptr;
    if (svc == nullptr) {
      result = fail_with_exception("instantiate " + std::string(service_class));
    } else {
      log::i(kTag, "hosting {} {}", api.label, service_class);
      log_context(svc);
#if ACL_PROFILE_AUTOMOTIVE
      hosts::media::MediaBridge::instance().set_audio_route(&audio_route_);
#endif
      result = call_lifecycle(cls, svc, "onCreate", "()V", false);
      if (result.is_ok())
        probe_managers(svc);  // the app's MediaSession now shows up
      // Session read uses the framework MediaSession; androidx uses
      // MediaSessionCompat (a separate follow-on) — skip it there.
      if (result.is_ok() && api.framework)
        result = read_session(cls, svc);
      if (result.is_ok())
        result = browse_root(cls, svc, api);
      env_->DeleteLocalRef(svc);
    }
    env_->DeleteLocalRef(cls);
    return result;
  }

  Error call_car_app(std::string_view service_class) override {
#if !ACL_PROFILE_AUTOMOTIVE
    (void)service_class;
    return Error::of(Status::NotApplicable,
                     "CAL host is automotive-profile only");
#else
    if (env_ == nullptr) {
      return Error::of(Status::NotStarted, "call_car_app before start()");
    }
    const std::string name = to_jni_name(service_class);
    jclass cls = env_->FindClass(name.c_str());
    if (cls == nullptr)
      return class_load_error("CarAppService", service_class);
    jclass cas_cls = env_->FindClass("androidx/car/app/CarAppService");
    if (cas_cls == nullptr ||
        env_->IsAssignableFrom(cls, cas_cls) != JNI_TRUE) {
      clear_exception();
      env_->DeleteLocalRef(cls);
      if (cas_cls != nullptr)
        env_->DeleteLocalRef(cas_cls);
      return Error::of(Status::NotApplicable,
                       std::string(service_class) + " is not a CarAppService");
    }
    env_->DeleteLocalRef(cas_cls);

    Error result = Error::ok();
    jmethodID ctor = env_->GetMethodID(cls, "<init>", "()V");
    jobject svc = ctor != nullptr ? env_->NewObject(cls, ctor) : nullptr;
    if (svc == nullptr) {
      result = fail_with_exception("instantiate " + std::string(service_class));
    } else {
      log::i(kTag, "hosting CarAppService {}", service_class);
      result = render_car_app(cls, svc);
      env_->DeleteLocalRef(svc);
    }
    env_->DeleteLocalRef(cls);
    return result;
#endif
  }

  Error shutdown() override {
    if (jvm_ != nullptr) {
      jvm_->DestroyJavaVM();  // blocks until non-daemon threads finish
      jvm_ = nullptr;
      env_ = nullptr;
      log::i(kTag, "{} shutdown", backend_name(backend()));
    }
    return Error::ok();
  }

 private:
  void clear_exception() {
    if (env_ != nullptr && env_->ExceptionCheck() == JNI_TRUE) {
      env_->ExceptionClear();
    }
  }

  // If an exception is pending, return its toString() (e.g. "java.lang.
  // NoClassDefFoundError: androidx/media/MediaBrowserServiceCompat") and clear
  // it; else "". Lets a FindClass failure distinguish a genuinely-absent class
  // from one that is present but cannot be linked (a missing dependency in its
  // hierarchy).
  std::string pending_exception_text() {
    if (env_ == nullptr || env_->ExceptionCheck() != JNI_TRUE)
      return {};
    jthrowable ex = env_->ExceptionOccurred();
    env_->ExceptionClear();
    if (ex == nullptr)
      return {};
    std::string out;
    jclass ex_cls = env_->GetObjectClass(ex);
    jmethodID to_string =
        env_->GetMethodID(ex_cls, "toString", "()Ljava/lang/String;");
    if (to_string != nullptr) {
      auto s = static_cast<jstring>(env_->CallObjectMethod(ex, to_string));
      if (env_->ExceptionCheck() == JNI_TRUE)
        env_->ExceptionClear();  // toString threw
      if (s != nullptr) {
        out = utf8(s);
        env_->DeleteLocalRef(s);
      }
    }
    env_->DeleteLocalRef(ex_cls);
    env_->DeleteLocalRef(ex);
    return out;
  }

  // Report a failed entry-class lookup: a link error (present-but-unloadable)
  // is a RuntimeError with the underlying exception; a truly absent class is
  // NotFound.
  Error class_load_error(std::string_view kind, std::string_view name) {
    const std::string exc = pending_exception_text();
    if (!exc.empty())
      return Error::of(Status::RuntimeError,
                       "could not load " + std::string(kind) + " " +
                           std::string(name) + ": " + exc);
    return Error::of(Status::NotFound, "class not found: " + std::string(name));
  }

  // If `obj` is an android.content.Context (Service/Activity now are), inject
  // the manifest package and log getPackageName() — proof the entry point
  // functions as a Context carrying the app's real identity (a stand-in for
  // attachBaseContext of a ContextImpl).
  void log_context(jobject obj) {
    jclass ctx_cls = env_->FindClass("android/content/Context");
    if (ctx_cls == nullptr) {
      clear_exception();
      return;
    }
    if (env_->IsInstanceOf(obj, ctx_cls) == JNI_TRUE) {
      jclass obj_cls = env_->GetObjectClass(obj);
      if (!config_.package_name.empty()) {
        jmethodID setter = env_->GetMethodID(obj_cls, "aclSetPackage",
                                             "(Ljava/lang/String;)V");
        if (setter != nullptr) {
          jstring pkg = env_->NewStringUTF(config_.package_name.c_str());
          env_->CallVoidMethod(obj, setter, pkg);
          env_->DeleteLocalRef(pkg);
        } else {
          clear_exception();
        }
      }
      jmethodID gpn =
          env_->GetMethodID(obj_cls, "getPackageName", "()Ljava/lang/String;");
      if (gpn != nullptr) {
        auto p = static_cast<jstring>(env_->CallObjectMethod(obj, gpn));
        log::i(kTag, "entry point is a Context: getPackageName()={}",
               p != nullptr ? utf8(p) : "?");
        if (p != nullptr)
          env_->DeleteLocalRef(p);
      }
      env_->DeleteLocalRef(obj_cls);
    }
    env_->DeleteLocalRef(ctx_cls);
  }

  // Exercise the svc/-backed Managers via getSystemService on the app's Context
  // — the framework itself calls these. Proves ActivityManager /
  // WindowManager+Display / MediaSessionManager are wired; the MediaSession the
  // app created shows up.
  void probe_managers(jobject ctx) {
    jclass ctx_cls = env_->GetObjectClass(ctx);
    jmethodID gss = env_->GetMethodID(ctx_cls, "getSystemService",
                                      "(Ljava/lang/String;)Ljava/lang/Object;");
    env_->DeleteLocalRef(ctx_cls);
    if (gss == nullptr) {
      clear_exception();
      return;
    }

    const auto svc = [&](const char* name) -> jobject {
      jstring s = env_->NewStringUTF(name);
      jobject o = env_->CallObjectMethod(ctx, gss, s);
      env_->DeleteLocalRef(s);
      if (env_->ExceptionCheck() == JNI_TRUE)
        env_->ExceptionClear();
      return o;
    };
    const auto call_int = [&](jobject o, const char* method) -> int {
      jclass c = env_->GetObjectClass(o);
      jmethodID m = env_->GetMethodID(c, method, "()I");
      const int v = m != nullptr ? env_->CallIntMethod(o, m) : -1;
      if (m == nullptr)
        clear_exception();
      env_->DeleteLocalRef(c);
      return v;
    };

    if (jobject am = svc("activity")) {
      log::i(kTag, "ActivityManager: memoryClass={} MB",
             call_int(am, "getMemoryClass"));
      env_->DeleteLocalRef(am);
    }
    if (jobject wm = svc("window")) {
      jclass c = env_->GetObjectClass(wm);
      jmethodID gdd =
          env_->GetMethodID(c, "getDefaultDisplay", "()Landroid/view/Display;");
      jobject d = gdd != nullptr ? env_->CallObjectMethod(wm, gdd) : nullptr;
      if (d != nullptr) {
        log::i(kTag, "WindowManager: display={}x{}", call_int(d, "getWidth"),
               call_int(d, "getHeight"));
        env_->DeleteLocalRef(d);
      } else {
        clear_exception();
      }
      env_->DeleteLocalRef(c);
      env_->DeleteLocalRef(wm);
    }
    if (jobject msm = svc("media_session")) {
      log::i(kTag, "MediaSessionManager: activeSessions={}",
             call_int(msm, "aclActiveSessionCount"));
      env_->DeleteLocalRef(msm);
    }
  }

  // Phase-2 ViewRoot traversal. If the Activity set a content View
  // (setContentView), run the measure -> layout -> draw pass
  // ViewRootImpl.performTraversals drives — against the WindowManager display
  // metrics, into a Bitmap-backed Canvas — and describe the resulting pixels.
  // Proves View(Context) + a real measure/layout/draw traversal over the app's
  // view tree renders verifiable output (no compositor).
#if ACL_GL_PRESENT
  // Stage 3 routing: does the decor tree host a SurfaceView the app renders GL
  // into (a GLSurfaceView, an engine's own subclass)? A plain SurfaceView is a
  // video surface and stays on the View-tree present; HostBootstrap decides.
  bool has_gl_surface_view(jobject view) {
    jclass boot = env_->FindClass("org/acl/internal/HostBootstrap");
    if (boot == nullptr) {
      clear_exception();
      return false;
    }
    bool r = false;
    if (jmethodID m = env_->GetStaticMethodID(boot, "hasGlSurfaceView",
                                              "(Landroid/view/View;)Z"))
      r = env_->CallStaticBooleanMethod(boot, m, view) == JNI_TRUE;
    clear_exception();
    env_->DeleteLocalRef(boot);
    return r;
  }

  // Looper-driven GL present (Flutter): hand the decor to PresentDriver.runGl,
  // which runs Looper.loop() so the real Choreographer dispatches Flutter's
  // vsync callbacks (clocked by a wp_presentation-armed timerfd), while a4l
  // builds the GL device + injects the Surface natively. Returns false if runGl
  // is unavailable (JVM backend / no PresentDriver) so the caller can fall back
  // to the self-rendering external loop.
  bool present_gl_looper(jobject view, int w, int h) {
    jclass pd = env_->FindClass("org/acl/internal/PresentDriver");
    if (pd == nullptr) {
      clear_exception();
      return false;
    }
    jmethodID run = env_->GetStaticMethodID(
        pd, "runGl",
        "(Landroid/view/View;IILjava/lang/String;Ljava/lang/String;)V");
    if (run == nullptr) {
      clear_exception();
      env_->DeleteLocalRef(pd);
      return false;
    }
    const std::string& pkg = config_.package_name;
    jstring title = env_->NewStringUTF(pkg.empty() ? "acl" : pkg.c_str());
    jstring appId =
        env_->NewStringUTF(pkg.empty() ? "org.acl.app" : pkg.c_str());
    log::i(kTag,
           "--present(gl): handing off to PresentDriver.runGl (looper owns "
           "dispatch + vsync)");
    env_->CallStaticVoidMethod(pd, run, view, w, h, title, appId);
    if (env_->ExceptionCheck() == JNI_TRUE)
      fail_with_exception("PresentDriver.runGl");
    if (title != nullptr)
      env_->DeleteLocalRef(title);
    if (appId != nullptr)
      env_->DeleteLocalRef(appId);
    env_->DeleteLocalRef(pd);
    return true;
  }

  // Inject a ready Surface into the SurfaceView (HostBootstrap reflection) so
  // its holder's surfaceCreated/Changed fire on the main thread and the app's
  // GLThread unblocks.
  void inject_gl_surface(jobject view, int w, int h) {
    jclass boot = env_->FindClass("org/acl/internal/HostBootstrap");
    if (boot == nullptr) {
      clear_exception();
      return;
    }
    if (jmethodID m = env_->GetStaticMethodID(boot, "injectGlSurface",
                                              "(Landroid/view/View;II)V"))
      env_->CallStaticVoidMethod(boot, m, view, w, h);
    clear_exception();
    env_->DeleteLocalRef(boot);
  }

  // Present a GLSurfaceView app (Stage 3). The app's OWN GLThread renders GL;
  // a4l creates the toplevel wl_surface + a wayland GL device on it (the
  // toplevel IS the GL surface, fullscreen first cut), injects a Surface into
  // the SurfaceView so the GLThread unblocks, and pumps wl events while the app
  // renders + eglSwapBuffers on its thread.
  void present_glsurfaceview(jobject view, int w, int h) {
    jobject gview = env_->NewGlobalRef(view);
    const std::string pkg =
        config_.package_name.empty() ? "acl" : config_.package_name;

    // Input seam (resolved once, used on the present-loop thread = this
    // thread): a compositor pointer/key becomes a MotionEvent/KeyEvent
    // dispatched to the decor, which routes to the GLSurfaceView — where
    // libGDX's AndroidInput listens. Touch hit-testing needs laid-out views, so
    // the configure hook measures/lays out the decor too.
    jclass vcls = env_->GetObjectClass(gview);
    jmethodID dispatch_touch = env_->GetMethodID(
        vcls, "dispatchTouchEvent", "(Landroid/view/MotionEvent;)Z");
    jmethodID dispatch_key = env_->GetMethodID(vcls, "dispatchKeyEvent",
                                               "(Landroid/view/KeyEvent;)Z");
    jmethodID measure = env_->GetMethodID(vcls, "measure", "(II)V");
    jmethodID layoutm = env_->GetMethodID(vcls, "layout", "(IIII)V");
    env_->DeleteLocalRef(vcls);
    jclass mecls = static_cast<jclass>(
        env_->NewGlobalRef(env_->FindClass("android/view/MotionEvent")));
    jmethodID me_obtain = env_->GetStaticMethodID(
        mecls, "obtain", "(JJIFFI)Landroid/view/MotionEvent;");
    jmethodID me_recycle = env_->GetMethodID(mecls, "recycle", "()V");
    jclass kecls = static_cast<jclass>(
        env_->NewGlobalRef(env_->FindClass("android/view/KeyEvent")));
    jmethodID ke_obtain = env_->GetMethodID(kecls, "<init>", "(II)V");
    clear_exception();
    auto down_time = std::make_shared<std::int64_t>(0);

    wm::GlPresentHooks hooks;
    hooks.configure = [this, gview, w, h, measure, layoutm](
                          void* wl_display, void* wl_surface, int cw,
                          int ch) -> bool {
      std::string err;
      auto dev = gfx::GlDevice::CreateWayland(wl_display, &err);
      if (!dev) {
        log::w(kTag, "glsv: CreateWayland failed: {}", err);
        return false;
      }
      {
        // Publish the device + wake the GLThread parked in get_display, so its
        // context is created on THIS wayland device (matching the window
        // surface it will make below).
        std::lock_guard<std::mutex> lk(g_gl_session.mtx);
        g_gl_session.device = std::move(dev);
        g_gl_session.wl_surface = wl_surface;
        g_gl_session.w = cw > 0 ? cw : w;
        g_gl_session.h = ch > 0 ? ch : h;
        g_gl_session.published();
      }
      g_gl_session.cv.notify_all();
      log::i(kTag,
             "glsv: GL device on acl's wl_display ({}); injecting Surface",
             g_gl_session.device->renderer());
      inject_gl_surface(gview, g_gl_session.w,
                        g_gl_session.h);  // -> surfaceCreated -> GLThread runs
      // Lay out the decor so dispatchTouchEvent hit-tests down to the
      // GLSurfaceView.
      if (measure != nullptr && layoutm != nullptr) {
        const jint mask = 0x3 << 30;  // MeasureSpec.EXACTLY(size)
        env_->CallVoidMethod(gview, measure,
                             (g_gl_session.w & ~mask) | (1 << 30),
                             (g_gl_session.h & ~mask) | (1 << 30));
        env_->CallVoidMethod(gview, layoutm, 0, 0, g_gl_session.w,
                             g_gl_session.h);
        clear_exception();
      }
      return true;
    };
    // No render hook -> external mode: the app's GLThread renders + swaps; a4l
    // pumps events.
    hooks.teardown = [] {
      std::lock_guard<std::mutex> lk(g_gl_session.mtx);
      g_gl_session.window.reset();
      g_gl_session.device.reset();
      g_gl_session.wl_surface = nullptr;
      g_gl_session.ready = false;
    };

    wm::InputCallback input = [this, gview, mecls, me_obtain, me_recycle,
                               dispatch_touch, kecls, ke_obtain, dispatch_key,
                               down_time](const wm::InputEvent& ev) {
      if (const auto* p = std::get_if<wm::PointerInput>(&ev)) {
        if (me_obtain == nullptr || dispatch_touch == nullptr)
          return;
        const jint action = motion_action(*p);
        if (action == 0)
          *down_time = input_now_ms();
        jobject me = obtain_motion(env_, mecls, me_obtain, *p,
                                   static_cast<jlong>(*down_time),
                                   static_cast<jlong>(input_now_ms()));
        if (me != nullptr) {
          const jboolean handled =
              env_->CallBooleanMethod(gview, dispatch_touch, me);
          static int idiag = 0;
          if (idiag < 12) {
            log::i(kTag, "glsv input: pointer action={} ({},{}) handled={}",
                   action, p->x, p->y, handled == JNI_TRUE);
            ++idiag;
          }
          if (me_recycle != nullptr)
            env_->CallVoidMethod(me, me_recycle);
          env_->DeleteLocalRef(me);
        }
        clear_exception();
      } else if (const auto* k = std::get_if<wm::KeyInput>(&ev)) {
        if (ke_obtain == nullptr || dispatch_key == nullptr)
          return;
        const jint action = k->action == wm::KeyInput::Action::Down ? 0 : 1;
        jobject ke = env_->NewObject(kecls, ke_obtain, action,
                                     acl_evdev_to_android_keycode(k->keycode));
        if (ke != nullptr) {
          env_->CallBooleanMethod(gview, dispatch_key, ke);
          env_->DeleteLocalRef(ke);
        }
        clear_exception();
      }
    };

    wm::present_gl_loop(w, h, pkg, pkg, hooks, input, config_.present_frames);
    env_->DeleteGlobalRef(gview);
    env_->DeleteGlobalRef(mecls);
    env_->DeleteGlobalRef(kecls);
  }
#endif

  void render_content_view(jobject activity) {
    jobject view = nullptr;
    // A launcher/trampoline Activity may synchronously start the real Activity
    // and finish() itself during its own onCreate (e.g. Pandora's
    // LauncherActivity -> Main), BEFORE the presenter opens. Present the
    // CURRENT top-of-stack decor, not the (now-finished) entry activity's own
    // decor — otherwise the real screen never shows and we're stuck on the
    // entry activity's frozen splash. In the ordinary case the top IS the entry
    // activity, so this returns the same decor.
    if (jclass boot = env_->FindClass("org/acl/internal/HostBootstrap");
        boot != nullptr) {
      if (jmethodID topm = env_->GetStaticMethodID(boot, "currentTopDecorView",
                                                   "()Landroid/view/View;"))
        view = env_->CallStaticObjectMethod(boot, topm);
      clear_exception();
      env_->DeleteLocalRef(boot);
    } else {
      clear_exception();  // JVM backend has no HostBootstrap; fall through to
                          // the entry decor
    }
    jclass acls = env_->GetObjectClass(activity);
    // Fall back to the entry activity's decor: a4l's helper (view-host demo)
    // first, then the standard activity.getWindow().getDecorView().
    if (view == nullptr) {
      if (jmethodID gcv = env_->GetMethodID(acls, "aclContentView",
                                            "()Landroid/view/View;");
          gcv != nullptr) {
        view = env_->CallObjectMethod(activity, gcv);
      }
      clear_exception();
    }
    if (view == nullptr) {
      if (jmethodID gw =
              env_->GetMethodID(acls, "getWindow", "()Landroid/view/Window;");
          gw != nullptr) {
        if (jobject window = env_->CallObjectMethod(activity, gw);
            window != nullptr) {
          jclass wcls = env_->GetObjectClass(window);
          if (jmethodID gdv = env_->GetMethodID(wcls, "getDecorView",
                                                "()Landroid/view/View;");
              gdv != nullptr) {
            view = env_->CallObjectMethod(window, gdv);
          }
          env_->DeleteLocalRef(wcls);
          env_->DeleteLocalRef(window);
        }
      }
      clear_exception();
    }
    env_->DeleteLocalRef(acls);
    if (view == nullptr) {
      clear_exception();
      return;
    }  // no content view set

    const int w = svc::window().display_width();
    const int h = svc::window().display_height();
    // MeasureSpec.makeMeasureSpec(size, EXACTLY): size in the low 30 bits,
    // mode 1.
    const jint mask = 0x3 << 30;
    const jint wspec = (w & ~mask) | (1 << 30);
    const jint hspec = (h & ~mask) | (1 << 30);

    jclass vcls = env_->GetObjectClass(view);
    jmethodID measure = env_->GetMethodID(vcls, "measure", "(II)V");
    jmethodID gmw = env_->GetMethodID(vcls, "getMeasuredWidth", "()I");
    jmethodID gmh = env_->GetMethodID(vcls, "getMeasuredHeight", "()I");
    jmethodID layout = env_->GetMethodID(vcls, "layout", "(IIII)V");
    jmethodID draw =
        env_->GetMethodID(vcls, "draw", "(Landroid/graphics/Canvas;)V");
    env_->DeleteLocalRef(vcls);
    if (measure == nullptr || gmw == nullptr || gmh == nullptr ||
        layout == nullptr || draw == nullptr) {
      clear_exception();
      env_->DeleteLocalRef(view);
      return;
    }

    // Attach the tree to a window (real Android's ViewRootImpl.setView) before
    // traversal — dispatchAttachedToWindow across the tree, needed by views
    // like Jetpack ComposeView.
    if (jclass boot = env_->FindClass("org/acl/internal/HostBootstrap");
        boot != nullptr) {
      if (jmethodID att = env_->GetStaticMethodID(boot, "attachDecorToWindow",
                                                  "(Landroid/view/View;)V"))
        env_->CallStaticVoidMethod(boot, att, view);
      if (env_->ExceptionCheck() == JNI_TRUE)
        env_->ExceptionClear();
      env_->DeleteLocalRef(boot);
    } else if (env_->ExceptionCheck() == JNI_TRUE) {
      // HostBootstrap is absent on the JVM backend (only the host-ART path
      // provides it); the failed FindClass left a pending NoClassDefFoundError
      // that would otherwise poison the traversal.
      env_->ExceptionClear();
    }

    // GPU present: drive the Choreographer-pumped present loop directly — its
    // per-frame doFrame pumps the looper so async content composes (Jetpack
    // Compose composes on the frame clock). The loop measures/lays out/draws
    // each frame, so do NOT measure/layout here first: the ComposeView's
    // measure/layout blocks on a composition that only runs once the loop's
    // doFrame pumps it (chicken-and-egg).
    if (config_.present) {
      if (const char* gpu = std::getenv("ACL_PRESENT_GPU");
          gpu != nullptr && *gpu != '\0') {
#if ACL_GL_PRESENT
        // GLSurfaceView (Stage 3): if the content hosts a GL SurfaceView, its
        // own GLThread renders GL to a wl_surface — route to the dedicated GL
        // present (the toplevel IS the GL surface), not the Skia View-tree
        // present, which cannot show the GL content. A video SurfaceView is
        // not one: it goes on with the View-tree present below.
        if (has_gl_surface_view(view)) {
          // Looper-driven GL present (Flutter needs the Choreographer ticked
          // for vsync). Falls back to the self-rendering external loop if
          // PresentDriver.runGl is unavailable.
          if (!present_gl_looper(view, w, h))
            present_glsurfaceview(view, w, h);
          env_->DeleteLocalRef(view);
          return;
        }
#endif
        // Default: the Looper-driven present (approach A). ACL_PRESENT_LEGACY
        // selects the old native poll loop (kept for comparison; it starves the
        // Android Looper so Compose hangs).
        const char* legacy = std::getenv("ACL_PRESENT_LEGACY");
        if (legacy != nullptr && *legacy != '\0')
          present_content_loop_gpu(view, w, h);
        else
          present_content_looper(view, w, h);
        env_->DeleteLocalRef(view);
        return;
      }
    }

    // Headless / non-GPU path: one-shot measure → layout → draw into a Bitmap.
    env_->CallVoidMethod(view, measure, wspec, hspec);
    const int mw = env_->CallIntMethod(view, gmw);
    const int mh = env_->CallIntMethod(view, gmh);
    log::i(kTag, "ViewRoot: performTraversals measured={}x{}, laying out {}x{}",
           mw, mh, w, h);
    env_->CallVoidMethod(view, layout, 0, 0, mw, mh);

    // Bitmap b = Bitmap.createBitmap(w, h); Canvas c = new Canvas(b);
    // view.draw(c);
    jclass bmp_cls = env_->FindClass("android/graphics/Bitmap");
    jclass canvas_cls = env_->FindClass("android/graphics/Canvas");
    jobject bmp = nullptr;
    if (bmp_cls != nullptr && canvas_cls != nullptr) {
      jmethodID cctor = env_->GetMethodID(canvas_cls, "<init>",
                                          "(Landroid/graphics/Bitmap;)V");
      if (cctor != nullptr) {
        bmp = create_bitmap(env_, bmp_cls, w, h);
        jobject canvas =
            bmp != nullptr ? env_->NewObject(canvas_cls, cctor, bmp) : nullptr;
        if (canvas == nullptr) {
          // Without a Canvas there is no draw and no present. Saying so beats a
          // silent no-op run that looks like success.
          if (env_->ExceptionCheck() == JNI_TRUE)
            env_->ExceptionClear();
          log::w(kTag, "content view not rendered: no Bitmap/Canvas ({}x{})", w,
                 h);
        }
        if (canvas != nullptr) {
          env_->CallVoidMethod(view, draw, canvas);
          // The app's view tree just ran arbitrary framework code, which can
          // throw — an unbound graphics native is the usual one (P2.4). Check
          // here: leaving it pending makes the NEXT JNI call that throws abort
          // the process with "unexpected pending exception", naming that
          // innocent call instead of this draw. Report what actually happened
          // and carry on.
          if (env_->ExceptionCheck() == JNI_TRUE) {
            log::w(kTag, "View.draw threw; the drawn content is incomplete");
            env_->ExceptionDescribe();  // names the throw (e.g. an
                                        // unimplemented Canvas native)
            env_->ExceptionClear();
          }
          // aclDescribe is a debug aid on a4l's Bitmap shim; the real
          // framework's Bitmap has no such method, so this lookup legitimately
          // fails there — clear it, or the pending NoSuchMethodError trips
          // ART's next "No pending exception expected" check.
          if (jmethodID describe =
                  env_->GetMethodID(bmp_cls, "aclDescribe", "()V");
              describe != nullptr) {
            env_->CallVoidMethod(bmp, describe);
          } else if (env_->ExceptionCheck() == JNI_TRUE) {
            env_->ExceptionClear();
          }
          // Present the content view in a Wayland window (--present), driving a
          // Choreographer loop: each vsync tick fires the app's frame callbacks
          // and re-draws. No-op if no compositor / built without wcs.
          // ACL_PRESENT_GPU routes to the GPU-native dma-buf loop (View.draw on
          // Ganesh Vulkan); default is the mature shm loop (which also carries
          // input/IME).
          if (config_.present) {
            const char* gpu = std::getenv("ACL_PRESENT_GPU");
            if (gpu != nullptr && *gpu != '\0')
              present_content_loop_gpu(view, w, h);
            else
              present_content_loop(view, bmp, canvas, w, h);
          }
          env_->DeleteLocalRef(canvas);
        }
      }
    }
    if (env_->ExceptionCheck() == JNI_TRUE)
      fail_with_exception("render content view");
    if (bmp != nullptr)
      env_->DeleteLocalRef(bmp);
    if (bmp_cls != nullptr)
      env_->DeleteLocalRef(bmp_cls);
    if (canvas_cls != nullptr)
      env_->DeleteLocalRef(canvas_cls);
    env_->DeleteLocalRef(view);
  }

  // Present the content view in a Wayland window via wm/ (wcs), driven by a
  // Choreographer-style loop: on each vsync tick the ViewRoot fires the app's
  // frame callbacks (android.view.Choreographer.aclDoFrame), re-runs the View
  // draw, and blits into the presenter's frame — the
  // ViewRootImpl.performTraversals
  // + Choreographer path. A static app (no frame callbacks) shows one frame and
  // stops; an animating one runs to the frame budget (--present-frames) or
  // close. The Bitmap's native pointer IS the gfx::Surface the View draws into.
  void present_content_loop(jobject view,
                            jobject bmp,
                            jobject canvas,
                            int w,
                            int h) {
    if (!wm::wayland_available()) {
      log::i(kTag,
             "--present: no Wayland compositor reachable; frame not shown");
      return;
    }
    jclass bmp_cls = env_->GetObjectClass(bmp);
    jmethodID ptr_m = env_->GetMethodID(bmp_cls, "aclPtr", "()J");
    env_->DeleteLocalRef(bmp_cls);
    if (ptr_m == nullptr) {
      // aclPtr() is a4l's Bitmap SHIM handing back the gfx::Surface the View
      // drew into, which this loop blits from. The REAL android.graphics.Bitmap
      // has no such method, so this shm path cannot serve a real app — it is
      // the shim/demo path.
      //
      // That is not a gap to close HERE: blitting a real Bitmap's pixels
      // through shm would be a CPU copy, and the architecture is the opposite
      // (ADR-4 / P2.4) — Skia renders through Ganesh Vulkan into a dma-buf with
      // a TILED format modifier, handed to the compositor for direct scanout,
      // zero copy, no detiling. That path exists and works: ACL_PRESENT_GPU=1
      // (present_content_looper), which real apps render through today. So
      // point the way rather than silently showing nothing.
      clear_exception();
      log::w(kTag,
             "--present: this Bitmap has no aclPtr(), so the shm present path "
             "(acl's Bitmap shim) "
             "cannot show a real app's frame. Use ACL_PRESENT_GPU=1 — the "
             "zero-copy tiled-dmabuf "
             "path Skia renders through. The app ran and drew; nothing will be "
             "shown.");
      return;
    }
    auto* surface =
        reinterpret_cast<const gfx::Surface*>(env_->CallLongMethod(bmp, ptr_m));
    if (surface == nullptr) {
      log::w(kTag,
             "--present: Bitmap.aclPtr() returned no surface; nothing will be "
             "shown");
      return;
    }

    jclass vcls = env_->GetObjectClass(view);
    jmethodID draw =
        env_->GetMethodID(vcls, "draw", "(Landroid/graphics/Canvas;)V");
    env_->DeleteLocalRef(vcls);

    // Choreographer.getInstance() + the per-frame pump. Optional: if the shim
    // isn't on the classpath we present a single static frame.
    jobject choreo = nullptr;
    jmethodID do_frame = nullptr;
    if (jclass ch_cls = env_->FindClass("android/view/Choreographer")) {
      if (jmethodID gi = env_->GetStaticMethodID(
              ch_cls, "getInstance", "()Landroid/view/Choreographer;"))
        choreo = env_->CallStaticObjectMethod(ch_cls, gi);
      do_frame = env_->GetMethodID(ch_cls, "aclDoFrame", "(J)J");
      env_->DeleteLocalRef(ch_cls);
    }
    // android.view.MotionEvent.obtain + the view's dispatchTouchEvent, for
    // pointer input. Optional: absent shims => input is simply not delivered.
    jobject motionevent_cls = nullptr;
    jmethodID me_obtain = nullptr, me_recycle = nullptr,
              dispatch_touch = nullptr;
    if (jclass mecls = env_->FindClass("android/view/MotionEvent")) {
      me_obtain = env_->GetStaticMethodID(mecls, "obtain",
                                          "(JJIFFI)Landroid/view/MotionEvent;");
      me_recycle = env_->GetMethodID(mecls, "recycle", "()V");
      motionevent_cls = env_->NewGlobalRef(mecls);
      env_->DeleteLocalRef(mecls);
    }
    // android.view.KeyEvent.obtain + the view's dispatchKeyEvent, for key
    // input.
    jobject keyevent_cls = nullptr;
    jmethodID ke_obtain = nullptr, dispatch_key = nullptr;
    if (jclass kecls = env_->FindClass("android/view/KeyEvent")) {
      ke_obtain = env_->GetMethodID(kecls, "<init>", "(II)V");
      keyevent_cls = env_->NewGlobalRef(kecls);
      env_->DeleteLocalRef(kecls);
    }
    if (jclass vc = env_->GetObjectClass(view)) {
      dispatch_touch = env_->GetMethodID(vc, "dispatchTouchEvent",
                                         "(Landroid/view/MotionEvent;)Z");
      dispatch_key = env_->GetMethodID(vc, "dispatchKeyEvent",
                                       "(Landroid/view/KeyEvent;)Z");
      env_->DeleteLocalRef(vc);
    }
    clear_exception();

    // IME: if the focused view produces an InputConnection, enable Wayland text
    // input; committed strings from the compositor's IME are delivered to it
    // via InputConnection.commitText.
    jobject input_conn = nullptr;
    jmethodID commit_text = nullptr, set_composing = nullptr,
              delete_surrounding = nullptr;
    bool want_ime = false;
    {
      jclass vc = env_->GetObjectClass(view);
      jmethodID create_ic =
          vc != nullptr ? env_->GetMethodID(
                              vc, "onCreateInputConnection",
                              "(Landroid/view/inputmethod/EditorInfo;)Landroid/"
                              "view/inputmethod/InputConnection;")
                        : nullptr;
      jclass ei_cls = env_->FindClass("android/view/inputmethod/EditorInfo");
      if (create_ic != nullptr && ei_cls != nullptr) {
        jmethodID ei_ctor = env_->GetMethodID(ei_cls, "<init>", "()V");
        jobject ei =
            ei_ctor != nullptr ? env_->NewObject(ei_cls, ei_ctor) : nullptr;
        jobject ic = ei != nullptr ? env_->CallObjectMethod(view, create_ic, ei)
                                   : nullptr;
        if (ic != nullptr) {
          input_conn = env_->NewGlobalRef(ic);
          if (jclass ic_cls = env_->GetObjectClass(ic)) {
            commit_text = env_->GetMethodID(ic_cls, "commitText",
                                            "(Ljava/lang/CharSequence;I)Z");
            set_composing = env_->GetMethodID(ic_cls, "setComposingText",
                                              "(Ljava/lang/CharSequence;I)Z");
            delete_surrounding =
                env_->GetMethodID(ic_cls, "deleteSurroundingText", "(II)Z");
            env_->DeleteLocalRef(ic_cls);
          }
          want_ime = commit_text != nullptr;
          env_->DeleteLocalRef(ic);
        }
        if (ei != nullptr)
          env_->DeleteLocalRef(ei);
      }
      if (vc != nullptr)
        env_->DeleteLocalRef(vc);
      if (ei_cls != nullptr)
        env_->DeleteLocalRef(ei_cls);
      clear_exception();
    }

    const std::string& pkg = config_.package_name;
    const auto render = [&](gfx::Surface& out, std::uint64_t frame_time_ns,
                            std::uint64_t /*idx*/) -> bool {
      if (choreo != nullptr && do_frame != nullptr)
        env_->CallLongMethod(choreo, do_frame,
                             static_cast<jlong>(frame_time_ns));
      if (env_->ExceptionCheck() == JNI_TRUE) {
        fail_with_exception("Choreographer.doFrame");
        return false;
      }
      if (draw != nullptr)
        env_->CallVoidMethod(view, draw, canvas);  // re-draw with updated state
      if (env_->ExceptionCheck() == JNI_TRUE) {
        fail_with_exception("View.draw");
        return false;
      }
      out.blit(surface->data());
      return true;  // present until the frame budget / window close
    };
    // Deliver a pointer as a MotionEvent and a key as a KeyEvent into the
    // content view.
    std::uint64_t down_time = 0;
    const auto on_pointer = [&, this](const wm::PointerInput& ev) {
      if (motionevent_cls == nullptr || me_obtain == nullptr ||
          dispatch_touch == nullptr)
        return;
      const jint action = motion_action(ev);
      if (action == 0)
        down_time = frame_index_now();
      const jlong t = static_cast<jlong>(frame_index_now());
      jobject me =
          obtain_motion(env_, static_cast<jclass>(motionevent_cls), me_obtain,
                        ev, static_cast<jlong>(down_time), t);
      if (me != nullptr) {
        env_->CallBooleanMethod(view, dispatch_touch, me);
        if (me_recycle != nullptr)
          env_->CallVoidMethod(me, me_recycle);
        env_->DeleteLocalRef(me);
      }
      if (env_->ExceptionCheck() == JNI_TRUE)
        clear_exception();
    };
    const auto on_key = [&, this](const wm::KeyInput& ev) {
      if (keyevent_cls == nullptr || ke_obtain == nullptr ||
          dispatch_key == nullptr)
        return;
      const jint action =
          ev.action == wm::KeyInput::Action::Down ? 0 : 1;  // ACTION_DOWN/UP
      jobject ke = env_->NewObject(static_cast<jclass>(keyevent_cls), ke_obtain,
                                   action, android_keycode(ev.keycode));
      if (ke != nullptr) {
        env_->CallBooleanMethod(view, dispatch_key, ke);
        env_->DeleteLocalRef(ke);
      }
      if (env_->ExceptionCheck() == JNI_TRUE)
        clear_exception();
    };
    // Route IME text through the app's InputConnection: preedit ->
    // setComposingText (composing), a final commit -> commitText.
    const auto on_text = [&, this](const wm::TextInput& ev) {
      const jmethodID m = ev.preedit ? set_composing : commit_text;
      log::i(kTag, "IME {}: {} bytes", ev.preedit ? "preedit" : "committed",
             ev.text.size());
      if (input_conn == nullptr || m == nullptr)
        return;
      jstring s = env_->NewStringUTF(ev.text.c_str());
      env_->CallBooleanMethod(input_conn, m, s, ev.cursor);
      if (s != nullptr)
        env_->DeleteLocalRef(s);
      if (env_->ExceptionCheck() == JNI_TRUE)
        clear_exception();
    };
    const auto on_delete = [&, this](const wm::DeleteSurroundingText& ev) {
      log::i(kTag, "IME delete-surrounding: before={} after={}", ev.before,
             ev.after);
      if (input_conn == nullptr || delete_surrounding == nullptr)
        return;
      env_->CallBooleanMethod(input_conn, delete_surrounding,
                              static_cast<jint>(ev.before),
                              static_cast<jint>(ev.after));
      if (env_->ExceptionCheck() == JNI_TRUE)
        clear_exception();
    };
    const wm::InputCallback input = [&](const wm::InputEvent& ev) {
      if (const auto* p = std::get_if<wm::PointerInput>(&ev))
        on_pointer(*p);
      else if (const auto* k = std::get_if<wm::KeyInput>(&ev))
        on_key(*k);
      else if (const auto* t = std::get_if<wm::TextInput>(&ev))
        on_text(*t);
      else if (const auto* d = std::get_if<wm::DeleteSurroundingText>(&ev))
        on_delete(*d);
    };
    wm::present_loop(w, h, pkg.empty() ? "acl" : pkg,
                     pkg.empty() ? "org.acl.app" : pkg, render, input, want_ime,
                     config_.present_frames);
    if (choreo != nullptr)
      env_->DeleteLocalRef(choreo);
    if (motionevent_cls != nullptr)
      env_->DeleteGlobalRef(motionevent_cls);
    if (keyevent_cls != nullptr)
      env_->DeleteGlobalRef(keyevent_cls);
    if (input_conn != nullptr)
      env_->DeleteGlobalRef(input_conn);
  }

  // S4b step 2: present the content view GPU-native. Each vsync tick, the app's
  // View.draw runs on a real android.graphics.Canvas backed by the Ganesh
  // Vulkan surface (begin_frame → Choreographer.doFrame → View.draw →
  // end_frame), and the resulting modifier-tiled dma-buf is presented via
  // zwp_linux_dmabuf_v1 — no CPU upload. Pointer/key input is delivered to the
  // View (via present_dmabuf_loop's wl_seat wiring); IME on this path is a
  // follow-up. Gated by ACL_PRESENT_GPU so the mature interactive shm loop
  // stays the default.
 protected:  // ArtVm's view-host demo drives this directly
  // Looper-driven present (approach A, default): hand the decor View to Java's
  // PresentDriver, which runs Looper.loop() so the Android main thread owns
  // Wayland dispatch and the real Choreographer drives frames — unblocking
  // Handler-posted async work (Jetpack Compose).
  void present_content_looper(jobject view, int w, int h) {
#if ACL_HAVE_VULKAN && ACL_HAVE_WCS
    jclass pd = env_->FindClass("org/acl/internal/PresentDriver");
    if (pd == nullptr) {
      clear_exception();
      log::w(kTag,
             "--present(gpu): PresentDriver not on the boot classpath; falling "
             "back to loop");
      present_content_loop_gpu(view, w, h);
      return;
    }
    jmethodID run = env_->GetStaticMethodID(
        pd, "run",
        "(Landroid/view/View;IILjava/lang/String;Ljava/lang/String;)V");
    if (run == nullptr) {
      clear_exception();
      env_->DeleteLocalRef(pd);
      present_content_loop_gpu(view, w, h);
      return;
    }
    const std::string& pkg = config_.package_name;
    jstring title = env_->NewStringUTF(pkg.empty() ? "acl" : pkg.c_str());
    jstring appId =
        env_->NewStringUTF(pkg.empty() ? "org.acl.app" : pkg.c_str());
    log::i(
        kTag,
        "--present(gpu): handing off to PresentDriver (looper owns dispatch)");
    env_->CallStaticVoidMethod(pd, run, view, w, h, title, appId);
    if (env_->ExceptionCheck() == JNI_TRUE)
      fail_with_exception("PresentDriver.run");
    if (title != nullptr)
      env_->DeleteLocalRef(title);
    if (appId != nullptr)
      env_->DeleteLocalRef(appId);
    env_->DeleteLocalRef(pd);
#else
    (void)view;
    (void)w;
    (void)h;
#endif
  }

  void present_content_loop_gpu(jobject view, int w, int h) {
#if ACL_HAVE_VULKAN && ACL_HAVE_WCS
    log::i(kTag, "--present(gpu): entered {}x{}, checking compositor…", w, h);
    if (!wm::wayland_available()) {
      log::i(
          kTag,
          "--present(gpu): no Wayland compositor reachable; frame not shown");
      return;
    }
    struct AclDmabuf {
      int fd;
      std::uint32_t width, height, plane_count;
      std::uint32_t offsets[4], strides[4];
      std::uint64_t modifier;
      std::uint32_t drm_format;
    };
    auto begin = reinterpret_cast<long (*)(int, int)>(
        ::dlsym(RTLD_DEFAULT, "acl_graphics_gpu_begin_frame"));
    auto finish = reinterpret_cast<bool (*)(int, AclDmabuf*)>(
        ::dlsym(RTLD_DEFAULT, "acl_graphics_gpu_end_frame"));
    if (begin == nullptr || finish == nullptr) {
      log::w(kTag,
             "--present(gpu): begin/end frame missing (libacl_graphics_jni?)");
      return;
    }
    // Wrap the persistent GPU SkSurface canvas once; begin_frame clears it each
    // tick.
    log::i(kTag, "--present(gpu): compositor ok, begin_frame…");
    const jlong ch = begin(w, h);
    if (ch == 0) {
      log::w(kTag, "--present(gpu): begin_frame failed");
      return;
    }
    log::i(kTag, "--present(gpu): begin_frame ok (ch={}), setting up loop…",
           ch);
    jclass canvasC = env_->FindClass("android/graphics/Canvas");
    jmethodID cctor =
        canvasC ? env_->GetMethodID(canvasC, "<init>", "(J)V") : nullptr;
    jobject canvas = cctor ? env_->NewObject(canvasC, cctor, ch) : nullptr;
    if (canvas == nullptr) {
      clear_exception();
      log::w(kTag, "--present(gpu): Canvas(long) failed");
      return;
    }
    jclass vcls = env_->GetObjectClass(view);
    jmethodID draw =
        env_->GetMethodID(vcls, "draw", "(Landroid/graphics/Canvas;)V");
    // Measure/layout each frame (after the doFrame pump) so async content —
    // Jetpack Compose composes on the frame clock — is sized before it draws.
    // MeasureSpec EXACTLY(w/h).
    jmethodID measure = env_->GetMethodID(vcls, "measure", "(II)V");
    jmethodID gmw = env_->GetMethodID(vcls, "getMeasuredWidth", "()I");
    jmethodID gmh = env_->GetMethodID(vcls, "getMeasuredHeight", "()I");
    jmethodID layout = env_->GetMethodID(vcls, "layout", "(IIII)V");
    env_->DeleteLocalRef(vcls);
    const jint ms_mask = 0x3 << 30;
    const jint wspec = (w & ~ms_mask) | (1 << 30);
    const jint hspec = (h & ~ms_mask) | (1 << 30);
    // Pump the main Looper each frame — async framework work (Jetpack Compose's
    // recomposer) posts to the Handler queue, which this native frame loop
    // otherwise never runs.
    jclass boot_cls = env_->FindClass("org/acl/internal/HostBootstrap");
    jmethodID pump =
        boot_cls ? env_->GetStaticMethodID(boot_cls, "pumpMainLooper", "(I)V")
                 : nullptr;
    if (boot_cls == nullptr)
      clear_exception();

    // Optional Choreographer pump (a4l's shim exposes aclDoFrame). On host ART
    // the REAL Choreographer is present: its getInstance() needs a vsync native
    // (DisplayEventReceiver) and has no aclDoFrame — so tolerate both (clear
    // the exception, skip it). The loop still re-draws the View each vsync
    // tick; a static View just repaints identically.
    jobject choreo = nullptr;
    jmethodID do_frame = nullptr;
    if (jclass ch_cls = env_->FindClass("android/view/Choreographer")) {
      if (jmethodID gi = env_->GetStaticMethodID(
              ch_cls, "getInstance", "()Landroid/view/Choreographer;")) {
        choreo = env_->CallStaticObjectMethod(ch_cls, gi);
        if (env_->ExceptionCheck() == JNI_TRUE) {
          env_->ExceptionClear();
          choreo = nullptr;
        }
      }
      if (choreo != nullptr)
        do_frame = env_->GetMethodID(ch_cls, "aclDoFrame", "(J)J");
      env_->DeleteLocalRef(ch_cls);
    }
    clear_exception();

    // Input: pointer -> MotionEvent.dispatchTouchEvent, key ->
    // KeyEvent.dispatchKeyEvent (same mapping as the shm present_content_loop;
    // IME on this path is a follow-up).
    jobject motionevent_cls = nullptr, keyevent_cls = nullptr;
    jmethodID me_obtain = nullptr, me_recycle = nullptr, ke_obtain = nullptr;
    jmethodID dispatch_touch = nullptr, dispatch_key = nullptr;
    if (jclass mecls = env_->FindClass("android/view/MotionEvent")) {
      me_obtain = env_->GetStaticMethodID(mecls, "obtain",
                                          "(JJIFFI)Landroid/view/MotionEvent;");
      me_recycle = env_->GetMethodID(mecls, "recycle", "()V");
      motionevent_cls = env_->NewGlobalRef(mecls);
      env_->DeleteLocalRef(mecls);
    }
    if (jclass kecls = env_->FindClass("android/view/KeyEvent")) {
      ke_obtain = env_->GetMethodID(kecls, "<init>", "(II)V");
      keyevent_cls = env_->NewGlobalRef(kecls);
      env_->DeleteLocalRef(kecls);
    }
    if (jclass vc = env_->GetObjectClass(view)) {
      dispatch_touch = env_->GetMethodID(vc, "dispatchTouchEvent",
                                         "(Landroid/view/MotionEvent;)Z");
      dispatch_key = env_->GetMethodID(vc, "dispatchKeyEvent",
                                       "(Landroid/view/KeyEvent;)Z");
      env_->DeleteLocalRef(vc);
    }
    clear_exception();
    std::uint64_t down_time = 0;
    const wm::InputCallback input = [&, this](const wm::InputEvent& ev) {
      if (const auto* p = std::get_if<wm::PointerInput>(&ev)) {
        if (motionevent_cls == nullptr || me_obtain == nullptr ||
            dispatch_touch == nullptr)
          return;
        const jint action = motion_action(*p);
        if (action == 0)
          down_time = frame_index_now();
        jobject me = obtain_motion(env_, static_cast<jclass>(motionevent_cls),
                                   me_obtain, *p, static_cast<jlong>(down_time),
                                   static_cast<jlong>(frame_index_now()));
        if (me != nullptr) {
          env_->CallBooleanMethod(view, dispatch_touch, me);
          if (me_recycle != nullptr)
            env_->CallVoidMethod(me, me_recycle);
          env_->DeleteLocalRef(me);
        }
        if (env_->ExceptionCheck() == JNI_TRUE)
          clear_exception();
      } else if (const auto* k = std::get_if<wm::KeyInput>(&ev)) {
        if (keyevent_cls == nullptr || ke_obtain == nullptr ||
            dispatch_key == nullptr)
          return;
        const jint action = k->action == wm::KeyInput::Action::Down ? 0 : 1;
        jobject ke =
            env_->NewObject(static_cast<jclass>(keyevent_cls), ke_obtain,
                            action, android_keycode(k->keycode));
        if (ke != nullptr) {
          env_->CallBooleanMethod(view, dispatch_key, ke);
          env_->DeleteLocalRef(ke);
        }
        if (env_->ExceptionCheck() == JNI_TRUE)
          clear_exception();
      }
    };

    const wm::DmabufFrameFn render =
        [&](int bufidx, const std::vector<std::uint64_t>&,
            std::uint64_t frame_time_ns, std::uint64_t idx,
            gfx::DmabufFrame* out) -> bool {
      if (idx > 0 && begin(w, h) == 0)
        return false;  // re-arm + clear (frame 0 pre-armed)
      if (choreo != nullptr && do_frame != nullptr)
        env_->CallLongMethod(choreo, do_frame,
                             static_cast<jlong>(frame_time_ns));
      if (env_->ExceptionCheck() == JNI_TRUE) {
        fail_with_exception("Choreographer.doFrame");
        return false;
      }
      // Run pending Handler work (Compose recomposition) posted by doFrame,
      // before measure.
      if (pump != nullptr && boot_cls != nullptr) {
        env_->CallStaticVoidMethod(boot_cls, pump, static_cast<jint>(256));
        if (env_->ExceptionCheck() == JNI_TRUE)
          clear_exception();
      }
      // measure → layout → draw (post-doFrame, so Compose has composed before
      // it lays out).
      if (measure != nullptr && layout != nullptr) {
        env_->CallVoidMethod(view, measure, wspec, hspec);
        const int mw = env_->CallIntMethod(view, gmw);
        const int mh = env_->CallIntMethod(view, gmh);
        env_->CallVoidMethod(view, layout, 0, 0, mw, mh);
        if (idx == 0)
          log::i(kTag, "--present(gpu): frame0 measured {}x{}", mw, mh);
      }
      if (draw != nullptr)
        env_->CallVoidMethod(view, draw, canvas);
      if (env_->ExceptionCheck() == JNI_TRUE) {
        fail_with_exception("View.draw");
        return false;
      }
      AclDmabuf f{};
      if (!finish(bufidx, &f) || f.fd < 0)
        return false;
      gfx::DmabufFrame fr{};
      fr.fd = f.fd;
      fr.width = f.width;
      fr.height = f.height;
      fr.plane_count = f.plane_count;
      for (std::uint32_t i = 0; i < f.plane_count && i < 4; ++i) {
        fr.planes[i].offset = f.offsets[i];
        fr.planes[i].stride = f.strides[i];
      }
      fr.modifier = f.modifier;
      fr.drm_format = f.drm_format;
      fr.modifier_tiled = f.modifier != 0;
      *out = fr;
      return true;
    };
    const std::string& pkg = config_.package_name;
    log::i(kTag, "--present(gpu): starting present_dmabuf_loop (budget={})",
           config_.present_frames);
    const bool ok = wm::present_dmabuf_loop(
        w, h, pkg.empty() ? "acl" : pkg, pkg.empty() ? "org.acl.app" : pkg,
        render, input,
        /*want_ime=*/false, config_.present_frames);
    log::i(kTag,
           "--present(gpu): View.draw → Ganesh Vulkan → dma-buf → Wayland {} "
           "(zero-copy)",
           ok ? "presented" : "did not present");
    if (choreo != nullptr)
      env_->DeleteLocalRef(choreo);
    if (canvas != nullptr)
      env_->DeleteLocalRef(canvas);
    if (canvasC != nullptr)
      env_->DeleteLocalRef(canvasC);
    if (motionevent_cls != nullptr)
      env_->DeleteGlobalRef(motionevent_cls);
    if (keyevent_cls != nullptr)
      env_->DeleteGlobalRef(keyevent_cls);
#else
    (void)view;
    (void)w;
    (void)h;
#endif
  }

 private:
  // Map a Linux evdev scancode to an Android KeyEvent keycode (a small
  // practical subset; unmapped keys become KEYCODE_UNKNOWN=0). Mirrors
  // Android's Generic.kl.
  static jint android_keycode(std::uint32_t evdev) {
    switch (evdev) {
      case 30:
        return 29;
      case 48:
        return 30;
      case 46:
        return 31;
      case 32:
        return 32;  // A B C D
      case 18:
        return 33;
      case 33:
        return 34;
      case 34:
        return 35;
      case 35:
        return 36;  // E F G H
      case 23:
        return 37;
      case 36:
        return 38;
      case 37:
        return 39;
      case 38:
        return 40;  // I J K L
      case 50:
        return 41;
      case 49:
        return 42;
      case 24:
        return 43;
      case 25:
        return 44;  // M N O P
      case 16:
        return 45;
      case 19:
        return 46;
      case 31:
        return 47;
      case 20:
        return 48;  // Q R S T
      case 22:
        return 49;
      case 47:
        return 50;
      case 17:
        return 51;
      case 45:
        return 52;  // U V W X
      case 21:
        return 53;
      case 44:
        return 54;  // Y Z
      case 2:
        return 8;
      case 3:
        return 9;
      case 4:
        return 10;
      case 5:
        return 11;  // 1 2 3 4
      case 6:
        return 12;
      case 7:
        return 13;
      case 8:
        return 14;
      case 9:
        return 15;  // 5 6 7 8
      case 10:
        return 16;
      case 11:
        return 7;  // 9 0
      case 28:
        return 66;  // ENTER
      case 57:
        return 62;  // SPACE
      case 1:
        return 4;  // ESC -> KEYCODE_BACK (no hardware back key on desktop)
      case 14:
        return 67;  // BACKSPACE -> KEYCODE_DEL
      case 15:
        return 61;  // TAB
      case 105:
        return 21;
      case 106:
        return 22;  // LEFT RIGHT
      case 103:
        return 19;
      case 108:
        return 20;  // UP DOWN
      default:
        return 0;  // KEYCODE_UNKNOWN
    }
  }

  // A monotonic timestamp (ms-ish) for MotionEvent times; wall-clock isn't
  // needed.
  static std::uint64_t frame_index_now() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000ull +
           static_cast<std::uint64_t>(ts.tv_nsec) / 1000000ull;
  }

  // Print + clear a pending exception and return a RuntimeError describing
  // `what`.
  Error fail_with_exception(const std::string& what) {
    if (env_->ExceptionCheck() == JNI_TRUE) {
      jthrowable t = env_->ExceptionOccurred();
      env_->ExceptionDescribe();  // stack to stderr (often empty for
                                  // linker-thrown errors)
      env_->ExceptionClear();
      log_throwable_chain(
          t);  // class + message + cause chain (names the missing class)
      if (t != nullptr)
        env_->DeleteLocalRef(t);
    }
    return Error::of(Status::RuntimeError, "failed to " + what);
  }

  // Log a throwable's type, message, and cause chain. A NoClassDefFoundError
  // thrown by the class linker often carries an empty stack but a message (or a
  // ClassNotFoundException cause) that names the missing class — the only place
  // the culprit surfaces.
  void log_throwable_chain(jthrowable t) {
    jclass thr_cls = env_->FindClass("java/lang/Throwable");
    jclass cls_cls = env_->FindClass("java/lang/Class");
    if (thr_cls == nullptr || cls_cls == nullptr) {
      clear_exception();
      return;
    }
    jmethodID m_getMessage =
        env_->GetMethodID(thr_cls, "getMessage", "()Ljava/lang/String;");
    jmethodID m_getCause =
        env_->GetMethodID(thr_cls, "getCause", "()Ljava/lang/Throwable;");
    jmethodID m_getName =
        env_->GetMethodID(cls_cls, "getName", "()Ljava/lang/String;");
    jthrowable cur =
        t;  // depth 0 is the caller-owned ref; causes below are ours to free
    bool owned = false;
    for (int depth = 0; cur != nullptr && depth < 8; ++depth) {
      jclass tc = env_->GetObjectClass(cur);
      auto jname = static_cast<jstring>(env_->CallObjectMethod(tc, m_getName));
      auto jmsg =
          static_cast<jstring>(env_->CallObjectMethod(cur, m_getMessage));
      const char* cname =
          jname != nullptr ? env_->GetStringUTFChars(jname, nullptr) : nullptr;
      const char* cmsg =
          jmsg != nullptr ? env_->GetStringUTFChars(jmsg, nullptr) : nullptr;
      log::w(kTag, "  {}: {} -- {}", depth == 0 ? "exception" : "caused by",
             cname != nullptr ? cname : "?",
             cmsg != nullptr ? cmsg : "(no message)");
      if (cname != nullptr)
        env_->ReleaseStringUTFChars(jname, cname);
      if (cmsg != nullptr)
        env_->ReleaseStringUTFChars(jmsg, cmsg);
      if (jname != nullptr)
        env_->DeleteLocalRef(jname);
      if (jmsg != nullptr)
        env_->DeleteLocalRef(jmsg);
      env_->DeleteLocalRef(tc);
      jthrowable cause =
          static_cast<jthrowable>(env_->CallObjectMethod(cur, m_getCause));
      const bool stop =
          cause == nullptr || env_->IsSameObject(cause, cur) == JNI_TRUE;
      if (owned)
        env_->DeleteLocalRef(cur);
      if (stop) {
        if (cause != nullptr)
          env_->DeleteLocalRef(cause);
        break;
      }
      cur = cause;
      owned = true;
    }
    clear_exception();
    env_->DeleteLocalRef(thr_cls);
    env_->DeleteLocalRef(cls_cls);
  }

  // Call onGetRoot(pkg, uid, null) and read BrowserRoot.getRootId(). `api`
  // supplies the framework-vs-androidx nested-class names.
  Error browse_root(jclass cls, jobject svc, const MbsApi& api) {
    const std::string sig =
        "(Ljava/lang/String;ILandroid/os/Bundle;)L" + api.browser_root + ";";
    jmethodID on_get_root = env_->GetMethodID(cls, "onGetRoot", sig.c_str());
    if (on_get_root == nullptr) {
      clear_exception();
      return Error::of(Status::NotFound, "no onGetRoot(String,int,Bundle)");
    }
    jstring pkg = env_->NewStringUTF("acl");
    jobject root = env_->CallObjectMethod(svc, on_get_root, pkg,
                                          static_cast<jint>(1000), nullptr);
    env_->DeleteLocalRef(pkg);
    if (env_->ExceptionCheck() == JNI_TRUE)
      return fail_with_exception("onGetRoot()");
    if (root == nullptr) {
      return Error::of(Status::RuntimeError,
                       "onGetRoot returned null (browse rejected)");
    }
    jclass root_cls = env_->GetObjectClass(root);
    jmethodID get_root_id =
        env_->GetMethodID(root_cls, "getRootId", "()Ljava/lang/String;");
    Error result = Error::ok();
    if (get_root_id == nullptr) {
      clear_exception();
      result = Error::of(Status::NotFound, "no BrowserRoot.getRootId()");
    } else {
      auto id = static_cast<jstring>(env_->CallObjectMethod(root, get_root_id));
      const char* c =
          id != nullptr ? env_->GetStringUTFChars(id, nullptr) : nullptr;
      log::i(kTag, "media browse root: {}", c != nullptr ? c : "?");
      if (c != nullptr)
        env_->ReleaseStringUTFChars(id, c);
      result = load_children(cls, svc, id, api);  // walk the root's children
      if (id != nullptr)
        env_->DeleteLocalRef(id);
    }
    env_->DeleteLocalRef(root_cls);
    env_->DeleteLocalRef(root);
    return result;
  }

  // Call onLoadChildren(parentId, new Result()) and enumerate the MediaItems
  // the app sent — their titles (in-process, no Binder). A String utf8
  // accessor.
  std::string utf8(jstring s) {
    if (s == nullptr)
      return {};
    const char* c = env_->GetStringUTFChars(s, nullptr);
    std::string out(c != nullptr ? c : "");
    if (c != nullptr)
      env_->ReleaseStringUTFChars(s, c);
    return out;
  }

  // MediaMetadata.getString(key), or `dflt` when the key is absent/null.
  std::string metadata_string(jobject md,
                              jmethodID get_string,
                              const char* key,
                              const char* dflt) {
    jstring k = env_->NewStringUTF(key);
    auto v = static_cast<jstring>(env_->CallObjectMethod(md, get_string, k));
    std::string out = v != nullptr ? utf8(v) : std::string(dflt);
    if (v != nullptr)
      env_->DeleteLocalRef(v);
    env_->DeleteLocalRef(k);
    return out;
  }

  Error load_children(jclass cls,
                      jobject svc,
                      jstring parent_id,
                      const MbsApi& api) {
    const std::string on_load_sig =
        "(Ljava/lang/String;L" + api.result_cls + ";)V";
    jmethodID on_load =
        env_->GetMethodID(cls, "onLoadChildren", on_load_sig.c_str());
    if (on_load == nullptr) {
      clear_exception();
      return Error::ok();
    }  // optional

    jclass result_cls = env_->FindClass(api.result_cls.c_str());
    jmethodID result_ctor = result_cls != nullptr
                                ? env_->GetMethodID(result_cls, "<init>", "()V")
                                : nullptr;
    jobject result = result_ctor != nullptr
                         ? env_->NewObject(result_cls, result_ctor)
                         : nullptr;
    if (result == nullptr) {
      clear_exception();
      return fail_with_exception("build Result");
    }

    env_->CallVoidMethod(svc, on_load, parent_id, result);
    if (env_->ExceptionCheck() == JNI_TRUE) {
      env_->DeleteLocalRef(result);
      env_->DeleteLocalRef(result_cls);
      return fail_with_exception("onLoadChildren()");
    }

    // list = result.aclValue()
    jobject list = env_->CallObjectMethod(
        result,
        env_->GetMethodID(result_cls, "aclValue", "()Ljava/lang/Object;"));
    Error result_err = Error::ok();
    if (list == nullptr) {
      log::i(kTag, "media children: (none sent)");
    } else {
      jclass list_cls = env_->FindClass("java/util/List");
      jmethodID size_m = env_->GetMethodID(list_cls, "size", "()I");
      jmethodID get_m =
          env_->GetMethodID(list_cls, "get", "(I)Ljava/lang/Object;");
      const jint n = env_->CallIntMethod(list, size_m);
      const std::string parent = utf8(parent_id);
      log::i(kTag, "media children of '{}': {} item(s)", parent, n);
      std::vector<std::string> titles;
      for (jint i = 0; i < n; ++i) {
        jobject item =
            env_->CallObjectMethod(list, get_m, i);  // MediaBrowser.MediaItem
        jclass item_cls = env_->GetObjectClass(item);
        const std::string desc_sig = "()L" + api.media_desc + ";";
        jobject desc = env_->CallObjectMethod(
            item,
            env_->GetMethodID(item_cls, "getDescription", desc_sig.c_str()));
        jclass desc_cls = env_->GetObjectClass(desc);
        auto title = env_->CallObjectMethod(  // CharSequence
            desc, env_->GetMethodID(desc_cls, "getTitle",
                                    "()Ljava/lang/CharSequence;"));
        std::string title_s = "(no title)";
        if (title != nullptr) {  // CharSequence.toString()
          jclass cs_cls = env_->GetObjectClass(title);
          auto s = static_cast<jstring>(env_->CallObjectMethod(
              title,
              env_->GetMethodID(cs_cls, "toString", "()Ljava/lang/String;")));
          title_s = utf8(s);
          if (s != nullptr)
            env_->DeleteLocalRef(s);
          env_->DeleteLocalRef(cs_cls);
          env_->DeleteLocalRef(title);
        }
        log::i(kTag, "  media item: {}", title_s);
        titles.push_back(title_s);
        env_->DeleteLocalRef(desc_cls);
        env_->DeleteLocalRef(desc);
        env_->DeleteLocalRef(item_cls);
        env_->DeleteLocalRef(item);
      }
      env_->DeleteLocalRef(list_cls);
      env_->DeleteLocalRef(list);
#if ACL_PROFILE_AUTOMOTIVE
      // Publish the browse tree snapshot northbound (Gate G1.5a).
      auto& bridge = hosts::media::MediaBridge::instance();
      bridge.publish_browse(parent, titles);
      log::i(kTag, "MediaBridge: browse snapshot root='{}' {} item(s)",
             bridge.browse_root(), bridge.browse_items().size());
#endif
    }
    env_->DeleteLocalRef(result);
    env_->DeleteLocalRef(result_cls);
    return result_err;
  }

#if ACL_PROFILE_AUTOMOTIVE
  // Walk a CarAppService -> Session -> Screen -> Template and render it through
  // the native CAL host (Gate G1.5b). In-process, no Binder (ADR-3).
  Error render_car_app(jclass cls, jobject svc) {
    jmethodID m_sess = env_->GetMethodID(cls, "onCreateSession",
                                         "()Landroidx/car/app/Session;");
    if (m_sess == nullptr) {
      clear_exception();
      return Error::of(Status::NotFound, "no onCreateSession()");
    }
    jobject session = env_->CallObjectMethod(svc, m_sess);
    if (env_->ExceptionCheck() == JNI_TRUE)
      return fail_with_exception("onCreateSession()");
    if (session == nullptr)
      return Error::of(Status::RuntimeError, "onCreateSession returned null");

    jclass sess_cls = env_->GetObjectClass(session);
    jmethodID m_screen = env_->GetMethodID(sess_cls, "onCreateScreen",
                                           "()Landroidx/car/app/Screen;");
    jobject screen = m_screen != nullptr
                         ? env_->CallObjectMethod(session, m_screen)
                         : nullptr;
    if (env_->ExceptionCheck() == JNI_TRUE) {
      env_->DeleteLocalRef(sess_cls);
      env_->DeleteLocalRef(session);
      return fail_with_exception("onCreateScreen()");
    }
    if (screen == nullptr) {
      env_->DeleteLocalRef(sess_cls);
      env_->DeleteLocalRef(session);
      return Error::of(Status::RuntimeError, "onCreateScreen returned null");
    }

    jclass screen_cls = env_->GetObjectClass(screen);
    jmethodID m_tmpl = env_->GetMethodID(screen_cls, "onGetTemplate",
                                         "()Landroidx/car/app/model/Template;");
    jobject tmpl =
        m_tmpl != nullptr ? env_->CallObjectMethod(screen, m_tmpl) : nullptr;
    Error result = Error::ok();
    if (env_->ExceptionCheck() == JNI_TRUE) {
      result = fail_with_exception("onGetTemplate()");
    } else if (tmpl == nullptr) {
      result = Error::of(Status::RuntimeError, "onGetTemplate returned null");
    } else {
      const hosts::cal::Template t = read_template(tmpl);
      auto& host = hosts::cal::CalHost::instance();
      host.render(t);
      log::i(kTag,
             "CalHost: rendered [{}] '{}' — {} row(s), limit {}, truncated={}",
             hosts::cal::template_kind_name(t.kind), t.title,
             host.visible_rows(), host.content_limit(), host.truncated());
      for (const std::string& line : host.lines())
        log::i(kTag, "  {}", line);
      env_->DeleteLocalRef(tmpl);
    }
    env_->DeleteLocalRef(screen_cls);
    env_->DeleteLocalRef(screen);
    env_->DeleteLocalRef(sess_cls);
    env_->DeleteLocalRef(session);
    return result;
  }

  // Deserialize a Template into the native model (Tier-1: ListTemplate). The
  // shim's acl* accessors substitute for the Bundleable read the host would do
  // over Binder.
  hosts::cal::Template read_template(jobject tmpl) {
    hosts::cal::Template t;
    jclass lt_cls = env_->FindClass("androidx/car/app/model/ListTemplate");
    if (lt_cls == nullptr || env_->IsInstanceOf(tmpl, lt_cls) != JNI_TRUE) {
      clear_exception();
      if (lt_cls != nullptr)
        env_->DeleteLocalRef(lt_cls);
      t.kind = hosts::cal::TemplateKind::Unknown;
      log::w(
          kTag,
          "CAL template is not a Tier-1 ListTemplate; rendering header only");
      return t;
    }
    t.kind = hosts::cal::TemplateKind::List;
    jclass tcls = env_->GetObjectClass(tmpl);
    auto title = static_cast<jstring>(env_->CallObjectMethod(
        tmpl, env_->GetMethodID(tcls, "aclTitle", "()Ljava/lang/String;")));
    if (title != nullptr) {
      t.title = utf8(title);
      env_->DeleteLocalRef(title);
    }
    jobject list = env_->CallObjectMethod(
        tmpl, env_->GetMethodID(tcls, "aclList",
                                "()Landroidx/car/app/model/ItemList;"));
    if (list != nullptr) {
      jclass il_cls = env_->GetObjectClass(list);
      jobject rows = env_->CallObjectMethod(
          list, env_->GetMethodID(il_cls, "aclRows", "()Ljava/util/List;"));
      if (rows != nullptr) {
        jclass list_cls = env_->FindClass("java/util/List");
        jmethodID size_m = env_->GetMethodID(list_cls, "size", "()I");
        jmethodID get_m =
            env_->GetMethodID(list_cls, "get", "(I)Ljava/lang/Object;");
        const jint n = env_->CallIntMethod(rows, size_m);
        for (jint i = 0; i < n; ++i) {
          jobject row = env_->CallObjectMethod(rows, get_m, i);
          jclass row_cls = env_->GetObjectClass(row);
          hosts::cal::Row r;
          auto rt = static_cast<jstring>(env_->CallObjectMethod(
              row,
              env_->GetMethodID(row_cls, "aclTitle", "()Ljava/lang/String;")));
          if (rt != nullptr) {
            r.title = utf8(rt);
            env_->DeleteLocalRef(rt);
          }
          auto rx = static_cast<jstring>(env_->CallObjectMethod(
              row,
              env_->GetMethodID(row_cls, "aclText", "()Ljava/lang/String;")));
          if (rx != nullptr) {
            r.text = utf8(rx);
            env_->DeleteLocalRef(rx);
          }
          t.rows.push_back(std::move(r));
          env_->DeleteLocalRef(row_cls);
          env_->DeleteLocalRef(row);
        }
        env_->DeleteLocalRef(list_cls);
        env_->DeleteLocalRef(rows);
      }
      env_->DeleteLocalRef(il_cls);
      env_->DeleteLocalRef(list);
    }
    env_->DeleteLocalRef(tcls);
    env_->DeleteLocalRef(lt_cls);
    return t;
  }
#endif  // ACL_PROFILE_AUTOMOTIVE

  // After onCreate, read the published MediaSession via getSessionToken() ->
  // Token -> MediaSession, and log its now-playing metadata + playback state
  // (in-process, no controller/Binder). No session is not an error.
  Error read_session(jclass cls, jobject svc) {
    jmethodID get_token = env_->GetMethodID(
        cls, "getSessionToken", "()Landroid/media/session/MediaSession$Token;");
    if (get_token == nullptr) {
      clear_exception();
      return Error::ok();
    }
    jobject token = env_->CallObjectMethod(svc, get_token);
    if (env_->ExceptionCheck() == JNI_TRUE)
      return fail_with_exception("getSessionToken()");
    if (token == nullptr) {
      return Error::ok();
    }  // app published no session

    jclass token_cls = env_->GetObjectClass(token);
    jobject session = env_->CallObjectMethod(
        token, env_->GetMethodID(token_cls, "aclSession",
                                 "()Landroid/media/session/MediaSession;"));
    jclass ses_cls =
        session != nullptr ? env_->GetObjectClass(session) : nullptr;

    std::string title = "(none)";
    std::string artist;
    int state = -1;
    if (session != nullptr) {
      jobject md = env_->CallObjectMethod(
          session, env_->GetMethodID(ses_cls, "aclMetadata",
                                     "()Landroid/media/MediaMetadata;"));
      if (md != nullptr) {
        jclass md_cls = env_->GetObjectClass(md);
        jmethodID get_string = env_->GetMethodID(
            md_cls, "getString", "(Ljava/lang/String;)Ljava/lang/String;");
        title = metadata_string(md, get_string, "android.media.metadata.TITLE",
                                "(none)");
        artist = metadata_string(md, get_string,
                                 "android.media.metadata.ARTIST", "");
        env_->DeleteLocalRef(md_cls);
        env_->DeleteLocalRef(md);
      }
      jobject ps = env_->CallObjectMethod(
          session,
          env_->GetMethodID(ses_cls, "aclPlaybackState",
                            "()Landroid/media/session/PlaybackState;"));
      if (ps != nullptr) {
        jclass ps_cls = env_->GetObjectClass(ps);
        state = env_->CallIntMethod(
            ps, env_->GetMethodID(ps_cls, "getState", "()I"));
        env_->DeleteLocalRef(ps_cls);
        env_->DeleteLocalRef(ps);
      }
    }
    log::i(kTag, "media session: title='{}' state={}", title, state);
#if ACL_PROFILE_AUTOMOTIVE
    // Publish northbound into the media bridge (Gate G1.5a) and report the
    // MPRIS projection a Linux desktop / OEM shell controller would consume.
    {
      auto& bridge = hosts::media::MediaBridge::instance();
      hosts::media::NowPlaying np;
      np.title = title;
      np.artist = artist;
      np.state = hosts::media::playback_from_state(state);
      bridge.publish(std::move(np));
      const auto m = bridge.mpris();
      log::i(kTag,
             "MediaBridge: published now-playing gen={} MPRIS "
             "PlaybackStatus={} title='{}'",
             bridge.generation(), m.playback_status, m.title);
    }
#endif
    if (session != nullptr)
      invoke_transport(ses_cls, session);
    if (ses_cls != nullptr)
      env_->DeleteLocalRef(ses_cls);
    if (session != nullptr)
      env_->DeleteLocalRef(session);
    env_->DeleteLocalRef(token_cls);
    env_->DeleteLocalRef(token);
    return Error::ok();
  }

  // Invoke one MediaSession.Callback transport method by name (no-op if
  // absent).
  void dispatch_callback(jobject cb, jclass cb_cls, const char* method) {
    jmethodID m = env_->GetMethodID(cb_cls, method, "()V");
    if (m == nullptr) {
      clear_exception();
      return;
    }
    env_->CallVoidMethod(cb, m);
    if (env_->ExceptionCheck() == JNI_TRUE) {
      env_->ExceptionDescribe();
      env_->ExceptionClear();
    }
  }

  // Drive transport controls in-process (no controller/Binder). Under the
  // automotive profile a controller (MPRIS / OEM shell) posts commands into the
  // media bridge; we drain that channel and dispatch each to the app's
  // MediaSession.Callback — the app's overrides react. Otherwise a fixed
  // Play/Pause pair is invoked directly.
  void invoke_transport(jclass ses_cls, jobject session) {
    jobject cb = env_->CallObjectMethod(
        session,
        env_->GetMethodID(ses_cls, "aclCallback",
                          "()Landroid/media/session/MediaSession$Callback;"));
    if (cb == nullptr) {
      clear_exception();
      return;
    }  // app set no callback
    jclass cb_cls = env_->GetObjectClass(cb);
#if ACL_PROFILE_AUTOMOTIVE
    auto& bridge = hosts::media::MediaBridge::instance();
    bridge.post_command(
        hosts::media::Command::Play);  // as an MPRIS controller would
    bridge.post_command(hosts::media::Command::Pause);
    hosts::media::Command c;
    while (bridge.next_command(c)) {
      const char* method = hosts::media::command_callback(c);
      log::i(kTag, "MediaBridge: dispatching command {} -> {}",
             hosts::media::command_name(c), method);
      dispatch_callback(cb, cb_cls, method);
      if (c == hosts::media::Command::Play) {
        // Playback started: the bridge routes the now-playing audio to the
        // device.
        const std::uint64_t frames = bridge.route_now_playing();
        log::i(kTag,
               "MediaBridge: routing now-playing '{}' to PipeWire ({} frames)",
               bridge.snapshot().title, frames);
      }
    }
#else
    for (const char* action : {"onPlay", "onPause"})
      dispatch_callback(cb, cb_cls, action);
#endif
    env_->DeleteLocalRef(cb_cls);
    env_->DeleteLocalRef(cb);
  }

  // Runs the ActivityLifecycleCallbacks that come before (`after` false) or
  // after the lifecycle method `method`: onActivityPreCreated and
  // onActivityPostCreated around onCreate, and so on. On Android
  // Activity.performCreate and its siblings run them; here the lifecycle
  // method is called itself, so HostBootstrap.activityCallbacks runs them. A
  // no-op where HostBootstrap is not loaded.
  void activity_callbacks(jobject activity, const char* method, bool after) {
    jclass boot = env_->FindClass("org/acl/internal/HostBootstrap");
    if (boot != nullptr) {
      jmethodID m =
          env_->GetStaticMethodID(boot, "activityCallbacks",
                                  "(Ljava/lang/Object;Ljava/lang/String;Z)V");
      jstring name = m != nullptr ? env_->NewStringUTF(method) : nullptr;
      if (name != nullptr) {
        env_->CallStaticVoidMethod(boot, m, activity, name,
                                   after ? JNI_TRUE : JNI_FALSE);
        env_->DeleteLocalRef(name);
      }
      env_->DeleteLocalRef(boot);
    }
    clear_exception();
  }

  // HostBootstrap.launchGoesOn: false once `activity` has finished or was
  // destroyed inside a lifecycle step. True where HostBootstrap is absent.
  bool launch_goes_on(jobject activity) {
    bool on = true;
    if (jclass boot = env_->FindClass("org/acl/internal/HostBootstrap")) {
      if (jmethodID m = env_->GetStaticMethodID(boot, "launchGoesOn",
                                                "(Ljava/lang/Object;)Z")) {
        const jboolean r = env_->CallStaticBooleanMethod(boot, m, activity);
        on = env_->ExceptionCheck() == JNI_TRUE || r == JNI_TRUE;
      }
      env_->DeleteLocalRef(boot);
    }
    clear_exception();
    return on;
  }

  // Invoke one lifecycle callback (found on `cls` or a superclass).
  // `pass_bundle` passes a null Bundle (a fresh launch); absence of the method
  // is not an error (a subclass may not override every callback beyond the ones
  // Activity defines).
  Error call_lifecycle(jclass cls,
                       jobject activity,
                       const char* method,
                       const char* sig,
                       bool pass_bundle) {
    jmethodID mid = env_->GetMethodID(cls, method, sig);
    if (mid ==
        nullptr) {  // shouldn't happen (Activity defines them), but be safe
      clear_exception();
      return Error::ok();
    }
    if (pass_bundle) {
      env_->CallVoidMethod(activity, mid,
                           nullptr);  // savedInstanceState = null
    } else {
      env_->CallVoidMethod(activity, mid);
    }
    if (env_->ExceptionCheck() == JNI_TRUE) {
      return fail_with_exception(std::string(method) + "()");
    }
    return Error::ok();
  }

  jobjectArray make_string_array(const std::vector<std::string>& args) {
    jclass str_cls = env_->FindClass("java/lang/String");
    if (str_cls == nullptr) {
      clear_exception();
      return nullptr;
    }
    jobjectArray arr =
        env_->NewObjectArray(static_cast<jsize>(args.size()), str_cls, nullptr);
    if (arr != nullptr) {
      for (std::size_t i = 0; i < args.size(); ++i) {
        jstring s = env_->NewStringUTF(args[i].c_str());
        env_->SetObjectArrayElement(arr, static_cast<jsize>(i), s);
        env_->DeleteLocalRef(s);
      }
    }
    env_->DeleteLocalRef(str_cls);
    return arr;
  }

 protected:
  VmConfig config_;
  JavaVM* jvm_ = nullptr;
  JNIEnv* env_ = nullptr;
#if ACL_PROFILE_AUTOMOTIVE
  ToneAudioRoute audio_route_;  // media bridge -> acl::audio -> PipeWire
#endif
};

// OpenJDK backend (ADR-0001 fallback): links HotSpot's JNI_CreateJavaVM. A
// stock JVM has no separately repopulatable boot classpath, so the vendored
// framework (boot_classpath) is folded into java.class.path ahead of the app
// classes. Stock JVM bytecode only — DEX is fed via the dex_to_jvm translator
// (--convert-dex).
class JvmVm final : public JniVm {
 public:
  explicit JvmVm(VmConfig config) : JniVm(Backend::Jvm, std::move(config)) {}

 protected:
  Error create_java_vm(JNIEnv*& env) override {
    std::vector<std::string> cp = config_.boot_classpath;
    cp.insert(cp.end(), config_.classpath.begin(), config_.classpath.end());

    std::vector<std::string> option_strings;
    option_strings.push_back("-Djava.class.path=" + join(cp, ':'));
    for (const std::string& opt : config_.options)
      option_strings.push_back(opt);

    std::vector<JavaVMOption> options;
    options.reserve(option_strings.size());
    for (std::string& s : option_strings) {
      options.push_back(JavaVMOption{s.data(), nullptr});
    }

    JavaVMInitArgs args{};
    args.version = JNI_VERSION_1_8;
    args.nOptions = static_cast<jint>(options.size());
    args.options = options.data();
    args.ignoreUnrecognized = JNI_FALSE;

    // dlopen the host libjvm.so with RTLD_LOCAL rather than link it
    // (DT_NEEDED). A direct link loads HotSpot into the global symbol scope on
    // EVERY run, so a subsequent --vm=art run's AOSP libopenjdk.so binds JVM_*
    // (e.g. Runtime.maxMemory -> JVM_MaxMemory) to the host HotSpot instead of
    // AOSP's libopenjdkjvm.so and crashes. RTLD_LOCAL keeps HotSpot's symbols
    // private to this backend, which only runs when --vm=jvm is explicitly
    // selected.
    using CreateVmFn = jint (*)(JavaVM**, void**, void*);
    const char* libjvm = ACL_JVM_LIBJVM;
    if (libjvm[0] == '\0') {
      return Error::of(
          Status::InvalidConfig,
          "no host libjvm.so detected at build time (--vm=jvm unavailable)");
    }
    void* handle = ::dlopen(libjvm, RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
      const char* e = ::dlerror();
      return Error::of(Status::RuntimeError, std::string("dlopen(") + libjvm +
                                                 ") failed: " + (e ? e : "?"));
    }
    auto create =
        reinterpret_cast<CreateVmFn>(::dlsym(handle, "JNI_CreateJavaVM"));
    if (create == nullptr) {
      return Error::of(Status::RuntimeError,
                       std::string("JNI_CreateJavaVM not found in ") + libjvm);
    }

    const jint rc = create(&jvm_, reinterpret_cast<void**>(&env), &args);
    if (rc != JNI_OK || jvm_ == nullptr) {
      jvm_ = nullptr;
      return Error::of(Status::RuntimeError, "JNI_CreateJavaVM failed (rc=" +
                                                 std::to_string(rc) + ")");
    }
    return Error::ok();
  }
};

// AudioSystem.listAudioPorts: the sound devices AudioManager.getDevices tells
// an app of. a4l plays to the host's default output and records from its
// default input, whatever they are, and is not told when they change: one
// built-in speaker and one built-in microphone, always there. The microphone is
// listed whether or not the app may use it, as on Android.
jint JNICALL list_audio_ports(JNIEnv* env,
                              jclass,
                              jobject ports,
                              jintArray generation) {
  constexpr jint kSuccess = 0;        // AudioManager.SUCCESS
  constexpr jint kError = -1;         // AudioManager.ERROR
  constexpr jint kSpeaker = 0x2;      // AudioSystem.DEVICE_OUT_SPEAKER
  constexpr jint kMic = -0x7ffffffc;  // DEVICE_IN_BUILTIN_MIC: 0x80000004
  constexpr jint kOutStereo = 0xc;    // AudioFormat.CHANNEL_OUT_STEREO
  constexpr jint kInMono = 0x10;      // AudioFormat.CHANNEL_IN_MONO
  constexpr jint kPcm16 = 2;          // AudioFormat.ENCODING_PCM_16BIT
  constexpr jint kRate = 48000;
  // The speaker's id is AudioBridge.SPEAKER_ID.
  struct Port {
    jint id, type, channels;
  };
  constexpr Port kPorts[] = {{1, kSpeaker, kOutStereo}, {2, kMic, kInMono}};

  if (ports == nullptr || generation == nullptr ||
      env->GetArrayLength(generation) < 1)
    return kError;
  if (env->PushLocalFrame(32) != 0)
    return kError;
  const auto ints = [env](std::initializer_list<jint> v) {
    jintArray a = env->NewIntArray(static_cast<jsize>(v.size()));
    if (a != nullptr && v.size() != 0)
      env->SetIntArrayRegion(a, 0, static_cast<jsize>(v.size()), v.begin());
    return a;
  };
  bool ok = false;
  jclass port = env->FindClass("android/media/AudioDevicePort");
  jclass handle = port ? env->FindClass("android/media/AudioHandle") : nullptr;
  jclass gain = handle ? env->FindClass("android/media/AudioGain") : nullptr;
  jclass list = gain ? env->FindClass("java/util/ArrayList") : nullptr;
  jmethodID new_handle =
      list ? env->GetMethodID(handle, "<init>", "(I)V") : nullptr;
  jmethodID new_port =
      new_handle
          ? env->GetMethodID(port, "<init>",
                             "(Landroid/media/AudioHandle;Ljava/lang/String;"
                             "[I[I[I[I[Landroid/media/AudioGain;I"
                             "Ljava/lang/String;[I[I)V")
          : nullptr;
  jmethodID add = new_port
                      ? env->GetMethodID(list, "add", "(Ljava/lang/Object;)Z")
                      : nullptr;
  if (add != nullptr) {
    // No name: AudioDeviceInfo.getProductName then gives the model's.
    jstring none = env->NewStringUTF("");
    jobjectArray gains = none ? env->NewObjectArray(0, gain, nullptr) : nullptr;
    ok = gains != nullptr;
    for (const Port& p : kPorts) {
      if (!ok)
        break;
      jobject h = env->NewObject(handle, new_handle, p.id);
      jintArray rates = h ? ints({kRate}) : nullptr;
      jintArray masks = rates ? ints({p.channels}) : nullptr;
      jintArray formats = masks ? ints({kPcm16}) : nullptr;
      jintArray empty = formats ? ints({}) : nullptr;
      jobject made =
          empty ? env->NewObject(port, new_port, h, none, rates, masks, empty,
                                 formats, gains, p.type, none, empty, empty)
                : nullptr;
      if (made != nullptr)
        env->CallBooleanMethod(ports, add, made);
      ok = made != nullptr && env->ExceptionCheck() == JNI_FALSE;
    }
  }
  if (env->ExceptionCheck() == JNI_TRUE) {
    env->ExceptionDescribe();
    env->ExceptionClear();
  }
  env->PopLocalFrame(nullptr);
  if (!ok)
    return kError;
  const jint one = 1;  // as listAudioPatches answers
  env->SetIntArrayRegion(generation, 0, 1, &one);
  return kSuccess;
}

// Host ART backend (ADR-0001 target): dlopens a prebuilt host ART's libart.so
// and boots it via the JNI Invocation API, so the app's DEX runs natively — no
// translation. ACL_ART_HOME points at the host ART tree's out/host/linux-x86
// (holds lib64/libart.so with RUNPATH=$ORIGIN so its deps resolve, plus
// apex/com.android.* with the core bootclasspath jars). M2 milestone: imageless
// + interpreter (-Xint); the dex2oat'd framework boot image and app OAT cache
// are M3.
class ArtVm final : public JniVm {
 public:
  explicit ArtVm(VmConfig config) : JniVm(Backend::Art, std::move(config)) {}

 protected:
  Error create_java_vm(JNIEnv*& env) override {
    const char* home_c = std::getenv("ACL_ART_HOME");
    if (home_c == nullptr || *home_c == '\0') {
      return Error::of(Status::InvalidConfig,
                       "ACL_ART_HOME not set: point it at a host ART build's "
                       "out/host/linux-x86 "
                       "(lib64/libart.so + apex/com.android.art). See "
                       "docs/art-host-spike.md");
    }
    const std::string home = home_c;

    // Host ART locates its runtime/data modules via these roots. Note the host
    // apex layout is mixed: the javalib bootclasspath jars + boot image live
    // under $HOME/apex/com.android.*/, but the ICU/tzdata *data* roots are the
    // non-apex $HOME/com.android.{i18n,tzdata} (that is where
    // etc/icu/icudt*.dat lives, and libicu_jni aborts at startup if
    // ANDROID_I18N_ROOT does not point at it).
    ::setenv("ANDROID_ROOT", home.c_str(), 1);
    ::setenv("ANDROID_ART_ROOT", (home + "/apex/com.android.art").c_str(), 1);
    ::setenv("ANDROID_I18N_ROOT", (home + "/com.android.i18n").c_str(), 1);
    ::setenv("ANDROID_TZDATA_ROOT", (home + "/com.android.tzdata").c_str(), 1);
    // What `meson install` put in ACL_PKGLIBDIR for ART to load by name:
    // libsoundpool.so, for SoundPool's static initializer. A boot class's
    // System.loadLibrary reaches the dynamic linker with the bare name, and
    // the linker searched LD_LIBRARY_PATH as it was when a4l started; neither
    // -Djava.library.path nor a setenv now is consulted. Opened here by its
    // path, the library is already loaded when that name is asked for, and
    // the linker hands the same one back. Nothing in it runs until ART calls
    // its JNI_OnLoad. An installed a4l then needs no launcher to name the
    // directory; ACL_ART_LIBPATH and LD_LIBRARY_PATH still come first for a
    // build tree, where there is nothing installed to open.
    {
      static void* soundpool = nullptr;
      const std::string lib = std::string(ACL_PKGLIBDIR) + "/libsoundpool.so";
      if (soundpool == nullptr && ::access(lib.c_str(), R_OK) == 0) {
        soundpool = ::dlopen(lib.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (soundpool == nullptr)
          log::w(kTag, "{}: {}", lib, ::dlerror());
      }
    }
    if (std::getenv("ANDROID_DATA") == nullptr) {
      // What Environment.getDataDirectory() names. It has to exist: an app
      // measures it with StatFs to learn how much room its data has. So it is
      // made here, in the user's data directory, which is where the apps'
      // files are kept: $XDG_DATA_HOME/a4l/android-data. It used to be a path
      // inside the ART install, which nothing made and which an installed
      // runtime would not let a user make.
      std::string data;
      // An XDG path must be absolute; a relative one is ignored, as the spec
      // says.
      if (const char* x = std::getenv("XDG_DATA_HOME");
          x != nullptr && x[0] == '/') {
        data = x;
      } else if (const char* h = std::getenv("HOME");
                 h != nullptr && h[0] == '/') {
        data = std::string(h) + "/.local/share";
      }
      if (!data.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(data, ec);
        // a4l's directory holds each app's data directory, so it is made 0700
        // whatever the umask: a group that could write it could replace one.
        ::mkdir((data + "/a4l").c_str(), 0700);
        data += "/a4l/android-data";
        std::filesystem::create_directories(data, ec);
        if (!std::filesystem::is_directory(data, ec)) {
          log::w(kTag, "cannot make {} for ANDROID_DATA; using the ART home",
                 data);
          data.clear();
        }
      }
      if (data.empty())
        data = home + "/acl-android-data";
      ::setenv("ANDROID_DATA", data.c_str(), 1);
    }

    // libart.so carries RUNPATH=$ORIGIN, so its lib64/ siblings resolve without
    // LD_LIBRARY_PATH; RTLD_GLOBAL exposes ART's JNI symbols to loaded natives.
    const std::string libart = home + "/lib64/libart.so";
    void* handle = ::dlopen(libart.c_str(), RTLD_NOW | RTLD_GLOBAL);
    if (handle == nullptr) {
      const char* e = ::dlerror();
      return Error::of(Status::Unavailable,
                       "dlopen(" + libart + ") failed: " + (e ? e : "?"));
    }
    using CreateVmFn = jint (*)(JavaVM**, void**, void*);
    auto create_vm =
        reinterpret_cast<CreateVmFn>(::dlsym(handle, "JNI_CreateJavaVM"));
    if (create_vm == nullptr) {
      return Error::of(Status::Unavailable,
                       "JNI_CreateJavaVM not found in " + libart);
    }

    // Core boot classpath (java.* + a few libs), in ART image order. ART loads
    // these DEX jars natively. config_.boot_classpath (a4l's android.jar stubs,
    // for the JVM backend) does not apply here — the real framework is an M3
    // boot image.
    struct BcpJar {
      const char* module;
      const char* apex;
    };
    static const BcpJar kBcp[] = {{"core-oj", "com.android.art"},
                                  {"core-libart", "com.android.art"},
                                  {"okhttp", "com.android.art"},
                                  {"bouncycastle", "com.android.art"},
                                  {"apache-xml", "com.android.art"},
                                  {"core-icu4j", "com.android.i18n"},
                                  {"conscrypt", "com.android.conscrypt"}};
    std::vector<std::string> bcp;
    for (const BcpJar& j : kBcp) {
      bcp.push_back(home + "/apex/" + j.apex + "/javalib/" + j.module + ".jar");
    }
    // P2.1 (ADR-0002): append the real framework to the BOOT classpath (not the
    // app classpath) so framework classes get boot-classloader identity as on
    // device — needed for framework internals that assume bootclasspath
    // residency. Colon- separated jars (framework-minus-apex,
    // framework-graphics, ext, ...).
    if (const char* ext = std::getenv("ACL_ART_BOOTCLASSPATH");
        ext != nullptr && *ext != '\0') {
      bcp.emplace_back(ext);
    }
    const std::string bcp_joined = join(bcp, ':');

    // Application classpath: the vendored android.* framework DEX (ADR-0002)
    // ahead of the app, so real framework classes (android.app.Activity, ...)
    // resolve — the JVM backend folds these into java.class.path from .class
    // dirs, but ART needs DEX, so ACL_ART_FRAMEWORK carries the d8'd framework
    // (colon-separated; shim dex before the android.jar-stub dex). Absent it,
    // only java.* is available and apps that touch the framework fail to load —
    // a static-main DEX still runs.
    std::vector<std::string> cp;
    if (const char* fw = std::getenv("ACL_ART_FRAMEWORK");
        fw != nullptr && *fw != '\0') {
      cp.emplace_back(fw);
    } else if (std::getenv("ACL_ART_BOOTCLASSPATH") == nullptr) {
      // Say so here, plainly. Without a framework ART can read, android.* does
      // not resolve, and the first thing that fails is the APP's own Activity —
      // "could not load class com.example.MainActivity: ClassNotFoundException"
      // — which points at the app rather than at the missing framework, and
      // costs an hour to see through. a4l's staged framework
      // (config_.boot_classpath) is .class files + android.jar: that is what
      // the JVM backend eats, but ART reads only DEX, so it is not usable here
      // and is NOT what ART is booting with.
      log::w(kTag,
             "no framework for ART: neither ACL_ART_FRAMEWORK (d8'd android.* "
             "DEX) nor "
             "ACL_ART_BOOTCLASSPATH (real framework jars) is set. acl's staged "
             "framework{} is "
             ".class/.jar, which ART cannot read. android.* will not resolve, "
             "so any app with an "
             "Activity fails to load its own class; a static-main DEX still "
             "runs. See "
             "docs/ndk-scope.md and tests/integration/run_activity_art_test.py "
             "for the d8 recipe.",
             config_.boot_classpath.empty()
                 ? ""
                 : (" (" + join(config_.boot_classpath, ':') + ")"));
    }
    // a4l's host-ART runtime bootstrap DEX (org.acl.internal.HostBootstrap):
    // the framework environment (main Looper, no-Binder ServiceManager, minimal
    // Context) an app expects the runtime to provide. Injected ahead of the app
    // so a pure app needs no setup.
    if (const char* hb = std::getenv("ACL_ART_HOST_BOOTSTRAP");
        hb != nullptr && *hb != '\0') {
      cp.emplace_back(hb);
    }
    cp.insert(cp.end(), config_.classpath.begin(), config_.classpath.end());

    std::vector<std::string> option_strings;
    option_strings.push_back("-Xbootclasspath:" + bcp_joined);
    option_strings.push_back("-Xbootclasspath-locations:" + bcp_joined);
    // P2.1: a dex2oat'd framework boot image (ACL_ART_BOOT_IMAGE) makes the
    // framework AOT-compiled on the bootclasspath. Without one, run imageless
    // with the JIT: it compiles hot methods in memory (no boot image needed) —
    // measured ~23x on hot compute vs the interpreter (jitbench: 44ms vs
    // 1039ms). JIT is now the DEFAULT. It was previously blocked because JIT-
    // compiled code uses implicit null-check SIGSEGVs that the interpreter
    // never emits, and a4l's signal shim mis-swapped ART's own worker/JIT/app
    // threads to the "null-ART" %fs (they're glibc but never crossed the bionic
    // boundary, so absent from the pairing table), making ART's fault handler
    // read a null Thread and re-enter fatally. Fixed in
    // src/ndk/bionic_runtime.cpp by keying that swap on is_glibc_fs() (a real
    // bionic-vs-glibc TCB test) instead of the pairing table. Force the
    // interpreter with ACL_ART_INT=1 (debugging, or to sidestep a dex the JIT
    // miscompiles).
    const bool force_int = std::getenv("ACL_ART_INT") != nullptr;
    if (const char* img = std::getenv("ACL_ART_BOOT_IMAGE");
        img != nullptr && *img != '\0') {
      // A boot image AOT-compiles + preverifies the framework (the app-launch
      // path runs before any JIT warmup) — but the APP dex is never in the
      // image, so it still needs the JIT to compile its hot methods. Compose
      // them: image for the framework, JIT for the app. ACL_ART_INT drops JIT.
      option_strings.push_back(std::string("-Ximage:") + img);
      // At the address it was built for, not where ART would move it. ART's
      // heap falls back to the 1-2 GB window whenever its preferred range is
      // in the way of a4l's brk area, which the kernel places up to 1 GB
      // above the executable; moved to its usual place in that window, the
      // image left no room for a 512 MB heap about one start in three ("No
      // region space mem map"). tools/build-boot-image.sh says where it goes.
      option_strings.push_back("-Xnorelocate");
      if (!force_int)
        option_strings.push_back("-Xusejit:true");
    } else if (force_int) {
      option_strings.push_back(
          "-Xint");  // opt-out: imageless interpret; no runtime dex2oat
    } else {
      option_strings.push_back("-Xusejit:true");  // default: imageless JIT
    }
    option_strings.push_back("-Djava.class.path=" + join(cp, ':'));
    // An Android app's directory is /, and libraries count on it. Only Java is
    // told: relative paths a4l was given go on meaning where it was started.
    option_strings.push_back("-Duser.dir=/");
    // Where System.loadLibrary resolves native libs not found in a
    // classloader's own nativeLibraryDir. Two sources, in priority order:
    //  - ACL_ART_LIBPATH: a4l's supplemental libs (libsoundpool.so — the
    //  android.media.SoundPool
    //    <clinit> loadLibrary("soundpool") — and any future supplemental .so).
    //  - ACL_BIONIC_SYSROOT: the staged bionic sysroot, home of the system NDK
    //  libs a4l provides
    //    (libandroid.so, liblog.so, ...). An app that calls
    //    System.loadLibrary("android") directly from Java — e.g. via ReLinker
    //    inside an androidx.startup Initializer — resolves it here; without it
    //    findLibrary returns null and the app hits UnsatisfiedLinkError.
    //    (System NDK libs pulled in as NEEDED deps of an app .so already load
    //    through the bionic linker; this covers only the explicit Java-side
    //    loadLibrary of a system lib name.)
    {
      std::string libpath;
      auto add = [&](const char* p) {
        if (p == nullptr || *p == '\0')
          return;
        if (!libpath.empty())
          libpath.push_back(':');
        libpath += p;
      };
      add(std::getenv("ACL_ART_LIBPATH"));
      add(std::getenv("ACL_BIONIC_SYSROOT"));
      if (!libpath.empty())
        option_strings.push_back(std::string("-Djava.library.path=") + libpath);
    }
    // Extra raw ART runtime options, space-separated (e.g. "-verbose:class
    // -verbose:jni" to surface the missing class behind an app-swallowed
    // NoClassDefFoundError). Debug/diagnostic.
    if (const char* opts = std::getenv("ACL_ART_OPTS");
        opts != nullptr && *opts != '\0') {
      std::string cur;
      for (const char* c = opts;; ++c) {
        if (*c == ' ' || *c == '\0') {
          if (!cur.empty()) {
            option_strings.push_back(cur);
            cur.clear();
          }
          if (*c == '\0')
            break;
        } else {
          cur.push_back(*c);
        }
      }
    }
    for (const std::string& opt : config_.options)
      option_strings.push_back(opt);
    // JVMTI exception-naming diagnostic (ACL_JVMTI_DIAG): load the JVMTI plugin
    // so GetEnv() can attach an Exception hook that names boot-classloader
    // NoClassDefFoundErrors. ACL_STALL_DIAG (the Java-stack sampler),
    // ACL_TRACE_EXIT and ACL_SUPPRESS_EXIT all need the same plugin — without
    // it install_jvmti_diag can't attach and they silently no-op.
    const bool jvmti_diag = [] {
      for (const char* v :
           {std::getenv("ACL_JVMTI_DIAG"), std::getenv("ACL_STALL_DIAG"),
            std::getenv("ACL_TRACE_EXIT"), std::getenv("ACL_SUPPRESS_EXIT")})
        if (v != nullptr && *v != '\0' && *v != '0')
          return true;
      return false;
    }();
    if (jvmti_diag) {
      option_strings.push_back(
          "-Xplugin:libopenjdkjvmti.so");  // non-debug — must match
                                           // libartbase.so
      option_strings.push_back("-XjdwpProvider:none");
    }

    std::vector<JavaVMOption> options;
    options.reserve(option_strings.size() + 1);
    for (std::string& s : option_strings) {
      options.push_back(JavaVMOption{s.data(), nullptr});
    }
    // ART calls this from Runtime.exit and Runtime.halt, where it would go on
    // to exit(): System.exit, and an app that ends itself with killProcess.
    // The devices the process holds are closed first, and the process ends
    // here without the VM being torn down, as at the end of a run.
    static char exit_option[] = "exit";
    options.push_back(
        JavaVMOption{exit_option, reinterpret_cast<void*>(+[](jint status) {
                       shutdown::exit_now(status);
                     })});

    JavaVMInitArgs args{};
    args.version = JNI_VERSION_1_6;
    args.nOptions = static_cast<jint>(options.size());
    args.options = options.data();
    args.ignoreUnrecognized = JNI_FALSE;

    const jint rc = create_vm(&jvm_, reinterpret_cast<void**>(&env), &args);
    if (rc != JNI_OK || jvm_ == nullptr) {
      jvm_ = nullptr;
      return Error::of(Status::RuntimeError,
                       "ART JNI_CreateJavaVM failed (rc=" + std::to_string(rc) +
                           "); ACL_ART_HOME=" + home);
    }
    if (jvmti_diag)
      install_jvmti_diag(jvm_);
    return Error::ok();
  }

  // ADR-0008: register the real framework's native methods from the host
  // libandroid_runtime so android.* natives (SystemProperties, Parcel,
  // resources, …) execute. Opt-in via ACL_ART_NATIVE, and only meaningful with
  // the real framework (framework-minus-apex) on the classpath so each
  // register_*'s FindClass resolves. Without it, fall back to a4l's shim
  // natives (the M2/M3 path). The host lib strips AndroidRuntime::startReg, but
  // the per-component register_android_*(env) functions are exported, so a4l
  // calls a curated set of the pure-framework ones directly (no
  // AndroidRuntime/gCurRuntime dependency).
  void register_natives(JNIEnv* env) override {
    // Back libandroid's NDK AAssetManager with the app APK, so an app's native
    // code (e.g. Flutter's engine loading its Dart kernel + flutter_assets) can
    // read assets. The APK is the app classpath entry; the provider opens it
    // lazily. Independent of the native floor below.
    if (!config_.classpath.empty()) {
      g_asset_apk_path = config_.classpath.front();
      acl::ndk::set_asset_provider(&acl_pkg_asset_open, &acl_pkg_asset_free,
                                   nullptr);
    }
    // The app's own bionic lib/<abi>/*.so loading (ADR-5) is orthogonal to the
    // framework native floor below — an app ships native code whether or not
    // the real libandroid_runtime is in play — so arm it first, ahead of the
    // floor's early returns.
    register_ndk_loadlibrary_override(
        env);  // opt-in (ACL_BIONIC_LINKER); no-op otherwise
    // NativeActivity's natives load its library through that same loader.
    register_native_activity_natives(env);
    // Ahead of the early returns: every path follows the host's zone.
    watch_time_zone(env);
    // And passes Java's environment changes to bionic's.
    register_env_mirror(env);
    const char* opt = std::getenv("ACL_ART_NATIVE");
    const char* home_c = std::getenv("ACL_ART_HOME");
    if (opt == nullptr || *opt == '\0' || home_c == nullptr ||
        *home_c == '\0') {
      register_framework_natives(env);  // shim floor (M2/M3)
      return;
    }
    const std::string lib =
        std::string(home_c) + "/lib64/libandroid_runtime.so";
    void* h = ::dlopen(lib.c_str(), RTLD_NOW | RTLD_GLOBAL);
    if (h == nullptr) {
      const char* e = ::dlerror();
      log::w(kTag,
             "ART native floor: dlopen({}) failed: {}; using shim natives", lib,
             e ? e : "?");
      register_framework_natives(env);  // fall back to the shim floor
      return;
    }
    // The framework native registrars the host libandroid_runtime exports (its
    // LayoutlibLoader host build compiles these device-independent-enough
    // natives — resources, input, os, db, animation). Each register_*(env)
    // FindClass'es its framework class and RegisterNatives; missing ones are
    // cleared and counted. This clears the real-Activity frontier (Resources ->
    // AssetManager native). Natives NOT here (View, Bitmap/Canvas,
    // Configuration) stay target-only — the P2.4 render subsystem
    // (docs/resources-host-scope.md, ADR-0008).
    static constexpr const char* kReg[] = {
        // resources
        "_ZN7android37register_android_content_AssetManagerEP7_JNIEnv",
        "_ZN7android38register_android_content_res_ApkAssetsEP7_JNIEnv",
        "_ZN7android33register_android_content_XmlBlockEP7_JNIEnv",
        "_ZN7android36register_android_content_StringBlockEP7_JNIEnv",
        // os / looper / props
        "_ZN7android36register_android_os_SystemPropertiesEP7_JNIEnv",
        "_ZN7android31register_android_os_SystemClockEP7_JNIEnv",
        "_ZN7android25register_android_os_TraceEP7_JNIEnv",
        "_ZN7android26register_android_os_ParcelEP7_JNIEnv",
        "_ZN7android32register_android_os_MessageQueueEP7_JNIEnv",
        "_ZN7android32register_android_os_FileObserverEP7_JNIEnv",
        // util
        "_ZN7android25register_android_util_LogEP7_JNIEnv",
        "_ZN7android30register_android_util_EventLogEP7_JNIEnv",
        "_ZN7android38register_android_text_AndroidCharacterEP7_JNIEnv",
        "_ZN7android39register_android_util_jar_StrictJarFileEP7_JNIEnv",
        // input / view (event plumbing; not the View/graphics render natives)
        "_ZN7android30register_android_view_KeyEventEP7_JNIEnv",
        "_ZN7android33register_android_view_MotionEventEP7_JNIEnv",
        "_ZN7android33register_android_view_InputDeviceEP7_JNIEnv",
        "_ZN7android34register_android_view_InputChannelEP7_JNIEnv",
        "_ZN7android37register_android_view_KeyCharacterMapEP7_JNIEnv",
        "_ZN7android37register_android_view_VelocityTrackerEP7_JNIEnv",
        "_ZN7android38register_android_view_InputEventSenderEP7_JNIEnv",
        "_ZN7android40register_android_view_InputEventReceiverEP7_JNIEnv",
        "_ZN7android44register_android_view_InputApplicationHandleEP7_JNIEnv",
        // database / animation
        "_ZN7android38register_android_database_CursorWindowEP7_JNIEnv",
        "_ZN7android38register_android_database_SQLiteGlobalEP7_JNIEnv",
        "_ZN7android37register_android_database_SQLiteDebugEP7_JNIEnv",
        "_ZN7android42register_android_database_SQLiteConnectionEP7_JNIEnv",
        // One symbol, split to fit the line.
        // NOLINTNEXTLINE(bugprone-suspicious-missing-comma)
        "_ZN7android47register_android_animation_PropertyValuesHolderEP7_"
        "JNIEnv",
    };
    using RegFn = jint (*)(JNIEnv*);
    int ok = 0, unavailable = 0;
    for (const char* sym : kReg) {
      auto fn = reinterpret_cast<RegFn>(::dlsym(h, sym));
      if (fn == nullptr) {
        ++unavailable;
        continue;
      }
      const jint rc = fn(env);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        ++unavailable;
        continue;
      }
      if (rc == JNI_OK)
        ++ok;
      else
        ++unavailable;
    }
    log::i(kTag,
           "ART native floor: {} framework native group(s) from "
           "libandroid_runtime "
           "({} unavailable)",
           ok, unavailable);
    // MotionEvent.transform(Matrix) / applyTransform(Matrix). The framework's
    // natives read the Matrix through libhwui's accessor, whose field id is
    // set by libhwui's own Matrix registration; a4l registers its own
    // android.graphics natives, so that id is null and the call aborts the
    // VM. ViewGroup transforms the event whenever it dispatches to a child
    // that was translated, scaled or rotated. Do the same work here: read the
    // nine values through Matrix.getValues and hand them to the exported
    // MotionEvent methods.
    {
      using XformFn = void (*)(void* self, const float (*m)[9]);
      static XformFn s_transform = nullptr;
      static XformFn s_apply = nullptr;
      static jmethodID s_get_values = nullptr;
      s_transform = reinterpret_cast<XformFn>(::dlsym(
          h, "_ZN7android11MotionEvent9transformERKNSt3__15arrayIfLm9EEE"));
      s_apply = reinterpret_cast<XformFn>(::dlsym(
          h,
          "_ZN7android11MotionEvent14applyTransformERKNSt3__15arrayIfLm9EEE"));
      jclass me = env->FindClass("android/view/MotionEvent");
      if (env->ExceptionCheck() == JNI_TRUE)
        env->ExceptionClear();
      if (s_transform != nullptr && s_apply != nullptr && me != nullptr) {
        static const auto run =
            +[](JNIEnv* e, jlong ptr, jobject matrix, XformFn fn) {
              if (ptr == 0 || matrix == nullptr || fn == nullptr)
                return;
              // Looked up at the first call, from the Matrix in hand: asking
              // for it at registration would initialize android.graphics.Matrix
              // before a4l's graphics natives exist, and fail its <clinit>.
              if (s_get_values == nullptr) {
                jclass mcls = e->GetObjectClass(matrix);
                s_get_values = e->GetMethodID(mcls, "getValues", "([F)V");
                e->DeleteLocalRef(mcls);
                if (s_get_values == nullptr)
                  return;  // NoSuchMethodError is pending
              }
              jfloatArray arr = e->NewFloatArray(9);
              if (arr == nullptr)
                return;  // OutOfMemoryError is pending
              e->CallVoidMethod(matrix, s_get_values, arr);
              float v[9];
              if (e->ExceptionCheck() == JNI_FALSE) {
                e->GetFloatArrayRegion(arr, 0, 9, v);
                fn(reinterpret_cast<void*>(ptr), &v);
              }
              e->DeleteLocalRef(arr);
            };
        const JNINativeMethod m[] = {
            {const_cast<char*>("nativeTransform"),
             const_cast<char*>("(JLandroid/graphics/Matrix;)V"),
             reinterpret_cast<void*>(
                 +[](JNIEnv* e, jclass, jlong ptr, jobject matrix) {
                   run(e, ptr, matrix, s_transform);
                 })},
            {const_cast<char*>("nativeApplyTransform"),
             const_cast<char*>("(JLandroid/graphics/Matrix;)V"),
             reinterpret_cast<void*>(
                 +[](JNIEnv* e, jclass, jlong ptr, jobject matrix) {
                   run(e, ptr, matrix, s_apply);
                 })},
        };
        if (env->RegisterNatives(me, m, 2) != JNI_OK) {
          log::w(kTag, "MotionEvent transform natives not registered");
          if (env->ExceptionCheck() == JNI_TRUE)
            env->ExceptionClear();
        }
      }
      if (me != nullptr)
        env->DeleteLocalRef(me);
    }
    // Parcel.writeStrongBinder / readStrongBinder, and BinderLink (#155).
    // The framework's natives tell a Java Binder from a proxy with class
    // ids its Binder registration sets; a4l has no kernel Binder and does
    // not run that registration, so a write of any IBinder would abort the
    // VM. See binder_link_jni.cpp.
    register_binder_natives(env);
    // libandroid_runtime's host build omits graphics-buffer natives, so supply
    // a4l's (the vendored android.hardware.HardwareBuffer's native underside
    // over a gbm dma-buf — Flutter external textures).
    register_acl_supplemental_natives(env);
    route_displaced_android_log(env);
    // Override InputEventReceiver.nativeDispose. The real one (just registered
    // above) destructs NativeInputEventReceiver, whose destructor calls
    // AndroidRuntime::getJNIEnv() — null on a4l (we run the JNI Invocation API
    // directly, never AndroidRuntime::startVm, so its mJavaVM is null) →
    // SIGSEGV on any window/overlay teardown (dismissing a Dialog/Popup/menu).
    // No-op it: the small native receiver + its InputChannel leak per torn-down
    // window instead of crashing the process.
    if (jclass ier = env->FindClass("android/view/InputEventReceiver")) {
      const JNINativeMethod m = {
          const_cast<char*>("nativeDispose"), const_cast<char*>("(J)V"),
          reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong) {})};
      if (env->RegisterNatives(ier, &m, 1) == JNI_OK)
        log::i(kTag,
               "InputEventReceiver.nativeDispose -> acl no-op (avoids "
               "AndroidRuntime::getJNIEnv)");
      env->DeleteLocalRef(ier);
    }
    // android.media.AudioSystem.<clinit> seeds OUT_CHANNEL_COUNT_MAX /
    // SAMPLE_RATE_HZ_{MAX,MIN} from three native getters. The host
    // libandroid_runtime (no audio HAL) does not register AudioSystem, so its
    // class init fails with UnsatisfiedLinkError and takes
    // AudioFormat/AudioTrack down with it (agrigolo.chubbyclick's metronome).
    // Bind the three getters to the AOSP constants (FCC_LIMIT + the sample-rate
    // bounds). ART's FindClass loads without running <clinit>, so this binds
    // before the app first touches the class.
    if (jclass as_cls = env->FindClass("android/media/AudioSystem")) {
      const JNINativeMethod m[] = {
          {const_cast<char*>("native_getMaxChannelCount"),
           const_cast<char*>("()I"),
           reinterpret_cast<void*>(
               +[](JNIEnv*, jclass) -> jint { return 24; })},
          {const_cast<char*>("native_getMaxSampleRate"),
           const_cast<char*>("()I"),
           reinterpret_cast<void*>(
               +[](JNIEnv*, jclass) -> jint { return 192000; })},
          {const_cast<char*>("native_getMinSampleRate"),
           const_cast<char*>("()I"),
           reinterpret_cast<void*>(
               +[](JNIEnv*, jclass) -> jint { return 4000; })},
          // ExoPlayer's constructor allocates an audio session id
          // (Util.generateAudioSessionIdV21 ->
          // AudioManager.generateAudioSessionId ->
          // AudioSystem.newAudioSessionId). Unbound, the whole
          // ExoPlayer:Playback thread dies and video_player's initialize()
          // hangs. Hand out a unique id.
          {const_cast<char*>("newAudioSessionId"), const_cast<char*>("()I"),
           reinterpret_cast<void*>(+[](JNIEnv*, jclass) -> jint {
             static std::atomic<jint> next{10000};
             return next.fetch_add(1, std::memory_order_relaxed);
           })},
      };
      if (env->RegisterNatives(as_cls, m, 4) == JNI_OK)
        log::i(kTag,
               "android.media.AudioSystem <clinit> getters bound "
               "(channel/sample-rate maxima, session id)");
      // A media player asks the audio HAL what it can do with key=value
      // queries (media3: "offloadVariableRateSupported" before it picks an
      // audio renderer). There is no HAL: the answer to every query is the
      // empty string, which a caller reads as "not supported", and a set is
      // accepted and does nothing. Bound one at a time, apart from the
      // getters above, so that a framework without one of them keeps the
      // rest.
      {
        const JNINativeMethod params[] = {
            {const_cast<char*>("getParameters"),
             const_cast<char*>("(Ljava/lang/String;)Ljava/lang/String;"),
             reinterpret_cast<void*>(
                 +[](JNIEnv* e, jclass, jstring) -> jstring {
                   return e->NewStringUTF("");
                 })},
            {const_cast<char*>("setParameters"),
             const_cast<char*>("(Ljava/lang/String;)I"),
             reinterpret_cast<void*>(
                 +[](JNIEnv*, jclass, jstring) -> jint { return 0; })},
            // What else a player asks before it opens a track. No offload and
            // no direct (passthrough) playback: audio is decoded to PCM and
            // mixed by the host. 0 is OFFLOAD_NOT_SUPPORTED and
            // DIRECT_PLAYBACK_NOT_SUPPORTED.
            {const_cast<char*>("native_get_offload_support"),
             const_cast<char*>("(IIIII)I"),
             reinterpret_cast<void*>(+[](JNIEnv*, jclass, jint, jint, jint,
                                         jint, jint) -> jint { return 0; })},
            {const_cast<char*>("getDirectPlaybackSupport"),
             const_cast<char*>("(Landroid/media/AudioFormat;Landroid/media/"
                               "AudioAttributes;)I"),
             reinterpret_cast<void*>(
                 +[](JNIEnv*, jclass, jobject, jobject) -> jint { return 0; })},
            // No direct profiles: SUCCESS with the caller's list left empty.
            {const_cast<char*>("getDirectProfilesForAttributes"),
             const_cast<char*>(
                 "(Landroid/media/AudioAttributes;Ljava/util/ArrayList;)I"),
             reinterpret_cast<void*>(
                 +[](JNIEnv*, jclass, jobject, jobject) -> jint { return 0; })},
            // The output a track plays into, as audio::Track describes it:
            // 48 kHz, an 80 ms buffer.
            {const_cast<char*>("getPrimaryOutputSamplingRate"),
             const_cast<char*>("()I"),
             reinterpret_cast<void*>(
                 +[](JNIEnv*, jclass) -> jint { return 48000; })},
            {const_cast<char*>("getPrimaryOutputFrameCount"),
             const_cast<char*>("()I"),
             reinterpret_cast<void*>(
                 +[](JNIEnv*, jclass) -> jint { return 3840; })},
            {const_cast<char*>("getOutputLatency"), const_cast<char*>("(I)I"),
             reinterpret_cast<void*>(
                 +[](JNIEnv*, jclass, jint) -> jint { return 80; })},
            {const_cast<char*>("isStreamActive"), const_cast<char*>("(II)Z"),
             reinterpret_cast<void*>(+[](JNIEnv*, jclass, jint, jint)
                                         -> jboolean { return JNI_FALSE; })},
            {const_cast<char*>("getMasterMute"), const_cast<char*>("()Z"),
             reinterpret_cast<void*>(
                 +[](JNIEnv*, jclass) -> jboolean { return JNI_FALSE; })},
            {const_cast<char*>("isMicrophoneMuted"), const_cast<char*>("()Z"),
             reinterpret_cast<void*>(
                 +[](JNIEnv*, jclass) -> jboolean { return JNI_FALSE; })},
            {const_cast<char*>("checkAudioFlinger"), const_cast<char*>("()I"),
             reinterpret_cast<void*>(
                 +[](JNIEnv*, jclass) -> jint { return 0; })},
        };
        for (const JNINativeMethod& p : params) {
          if (env->RegisterNatives(as_cls, &p, 1) != JNI_OK)
            env->ExceptionClear();
        }
      }
      env->DeleteLocalRef(as_cls);
    }
    // android.media.AudioTrack: the host libandroid_runtime registers none of
    // its natives (it has no audio HAL), so the first call an app makes on
    // it is an UnsatisfiedLinkError. a4l's own, over audio::Track.
    register_audio_track_natives(env);
    // android.media.ToneGenerator, likewise: an app that makes one (a dialer,
    // for its key tones) gets an UnsatisfiedLinkError from the constructor.
    register_tone_generator_natives(env);
    register_audio_record_natives(env);
    register_media_player_natives(env);
    register_media_recorder_natives(env);
    register_camcorder_profile_natives(env);
    // A recording hears the microphone only while the desktop's permission
    // store allows this package one; it is asked at each start. The package
    // is also the name the input stream carries on the desktop.
    if (!config_.package_name.empty()) {
      audio::Capture capture;
      capture.app_name = config_.package_name;
      capture.allowed = [pkg = config_.package_name] {
        return acl::permission::device_allowed("microphone", pkg);
      };
      audio::set_capture(std::move(capture));
    }
    // androidx.media3 / MediaSessionCompat build AudioAttributes from a legacy
    // stream type (setPlaybackToLocal ->
    // AudioAttributes.Builder.setLegacyStreamType), which consults
    // AudioProductStrategy.getAudioProductStrategies(). That native lists the
    // vendor audio-policy engine's product strategies; the host
    // libandroid_runtime (no audio HAL / policy config) does not register it,
    // so the UnsatisfiedLinkError takes the media session down with it. a4l has
    // no audio policy engine, so the truthful answer is "no strategies": report
    // AudioSystem.SUCCESS and leave the caller's ArrayList empty.
    // AudioAttributes then falls through to the platform's own legacy stream ->
    // content-type mapping (its strategy branch is guarded by size() > 0).
    if (jclass aps_cls = find_class_optional(
            env, "android/media/audiopolicy/AudioProductStrategy")) {
      const JNINativeMethod m = {
          const_cast<char*>("native_list_audio_product_strategies"),
          const_cast<char*>("(Ljava/util/ArrayList;)I"),
          reinterpret_cast<void*>(
              +[](JNIEnv*, jclass, jobject) -> jint { return 0; })};
      if (env->RegisterNatives(aps_cls, &m, 1) == JNI_OK)
        log::i(kTag,
               "AudioProductStrategy.native_list_audio_product_strategies -> "
               "acl empty "
               "(no audio policy engine; legacy stream mapping applies)");
      env->DeleteLocalRef(aps_cls);
    }
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    // ExoPlayer/video_player call Surface.isValid()/release() on the output
    // Surface (a4l's ImageReader producer Surface, mNativeObject = ReaderCtx).
    // Surface(long) is pure-Java on a4l, so these natives are otherwise absent;
    // an unbound nativeIsValid kills the ExoPlayer:Playback thread. A non-null
    // handle is valid; release is a no-op (the ImageReader owns the buffers),
    // but for a Surface of another process.
    if (jclass sf = find_class_optional(env, "android/view/Surface")) {
      const JNINativeMethod m[] = {
          {const_cast<char*>("nativeIsValid"), const_cast<char*>("(J)Z"),
           reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong p) -> jboolean {
             return p != 0 ? JNI_TRUE : JNI_FALSE;
           })},
          {const_cast<char*>("nativeRelease"), const_cast<char*>("(J)V"),
           reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong p) {
#if ACL_HAVE_GL
             remote_surface_released(reinterpret_cast<void*>(p));
#else
             (void)p;
#endif
           })},
          // ExoPlayer's VideoFrameReleaseHelper hints the display frame rate;
          // a4l presents on wp_presentation, so accept + ignore it (0 =
          // NO_ERROR).
          {const_cast<char*>("nativeSetFrameRate"),
           const_cast<char*>("(JFII)I"),
           reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong, jfloat, jint,
                                       jint) -> jint { return 0; })},
          // new Surface(SurfaceTexture) -> nativeCreateFromSurfaceTexture.
          // A player showing video on a TextureView decodes into one, and
          // media3/ExoPlayer's PlaceholderSurface wraps a throwaway
          // SurfaceTexture the same way. Return a MediaCodec-decodable
          // producer (a ReaderCtx over a BufferQueue) as mNativeObject that
          // knows its SurfaceTexture: a decoder's frames go to it.
          {const_cast<char*>("nativeCreateFromSurfaceTexture"),
           const_cast<char*>("(Landroid/graphics/SurfaceTexture;)J"),
           reinterpret_cast<void*>(
               +[](JNIEnv* e, jclass, jobject surfaceTexture) -> jlong {
#if ACL_HAVE_GL
                 const jlong handle = st_handle_of(e, surfaceTexture);
                 const jlong producer =
                     image_reader_make_producer(e, 0, 0, st_id_of(handle));
                 if (handle != 0 && producer != 0) {
                   std::lock_guard<std::mutex> lk(g_st_gl_mtx);
                   g_st_handle_by_surface[producer] = handle;
                   jweak& weak = g_st_weak_by_surface[producer];
                   if (weak != nullptr)
                     e->DeleteWeakGlobalRef(weak);
                   weak = e->NewWeakGlobalRef(surfaceTexture);
                 }
                 return producer;
#else
             (void)e; (void)surfaceTexture; return 0;
#endif
               })},
      };
      if (env->RegisterNatives(sf, m, 4) == JNI_OK)
        log::i(kTag,
               "android.view.Surface.nativeIsValid/nativeRelease/"
               "nativeSetFrameRate/"
               "nativeCreateFromSurfaceTexture bound");
#if ACL_HAVE_GL
      // A Surface in a Parcel (runtime/remote_surface.h). One that is not the
      // plane's is written as none, and is read as one that is not valid.
      const JNINativeMethod parcel[] = {
          {const_cast<char*>("nativeWriteToParcel"),
           const_cast<char*>("(JLandroid/os/Parcel;)V"),
           reinterpret_cast<void*>(&surface_write_to_parcel)},
          { const_cast<char*>("nativeReadFromParcel"),
            const_cast<char*>("(JLandroid/os/Parcel;)J"),
            reinterpret_cast<void*>(&surface_read_from_parcel) }};
      if (env->RegisterNatives(sf, parcel, 2) != JNI_OK &&
          env->ExceptionCheck() == JNI_TRUE)
        env->ExceptionClear();
#endif
      // Surface.destroy() is what a SurfaceView calls on its Surface when it
      // is taken out of its window, and release() follows it. Unbound, taking
      // out a view with a SurfaceView under it threw UnsatisfiedLinkError from
      // ViewGroup.removeView, and the rest of the removal did not happen
      // (Spotify 9, leaving its home screen). There is nothing behind the
      // Surface for it to free here, as for release. Registered alone, so a
      // framework without it does not lose the four above.
      const JNINativeMethod destroy = {
          const_cast<char*>("nativeDestroy"), const_cast<char*>("(J)V"),
          reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong) {})};
      if (env->RegisterNatives(sf, &destroy, 1) != JNI_OK &&
          env->ExceptionCheck() == JNI_TRUE)
        env->ExceptionClear();
      // Surface.forceScopedDisconnect() is what a SurfaceView calls after it
      // has told its callbacks the surface is gone, so that a client that did
      // not let go of it can connect to it again. Unbound, each time a
      // SurfaceView with a Surface was hidden or covered the call threw
      // UnsatisfiedLinkError out of its pre-draw listener or out of an
      // Activity's onDestroy (Spotify 9, its now-playing screen). There is no
      // producer connection on this side to cut: 0, no error.
      const JNINativeMethod disconnect = {
          const_cast<char*>("nativeForceScopedDisconnect"),
          const_cast<char*>("(J)I"),
          reinterpret_cast<void*>(
              +[](JNIEnv*, jclass, jlong) -> jint { return 0; })};
      if (env->RegisterNatives(sf, &disconnect, 1) != JNI_OK &&
          env->ExceptionCheck() == JNI_TRUE)
        env->ExceptionClear();
      env->DeleteLocalRef(sf);
    }
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    // android.graphics.HardwareRendererObserver — Chromium WebView's AwContents
    // attaches a frame-metrics observer (FrameMetrics), whose natives live in
    // libhwui (dropped by a4l). Unbound, nCreateObserver throws
    // UnsatisfiedLinkError and AwContents.<init> fails -> WebView inflation
    // fails. a4l has no hwui frame timeline: hand back an observer handle and
    // report "no frame data" (nGetNextBuffer=-1).
    //
    // The handle MUST be a real object, not a dummy sentinel:
    // HardwareRendererObserver.<init> wraps it in
    // com.android.internal.util.VirtualRefBasePtr, which immediately
    // nIncStrong()s it (and nDecStrong()s on release). graphics_jni's
    // VirtualRefBasePtr natives reinterpret_cast the handle to a
    // VirtualLightRefBase (vptr@0, atomic<int32_t> refcount@8) and
    // inc/decStrong it, deleting at zero — so a sentinel like 1 dereferences
    // ~0x9 and SIGSEGVs (which WebView's crashpad then turns into a fatal
    // _exit). Return an ABI-identical VirtualLightRefBase so the inc/decStrong
    // round-trips and frees cleanly on GC.
    if (jclass hro = find_class_optional(
            env, "android/graphics/HardwareRendererObserver")) {
      struct AclVirtualLightRef {  // layout-compatible with graphics_jni's
                                   // VirtualLightRefBase
        virtual ~AclVirtualLightRef() = default;
        mutable std::atomic<std::int32_t> ref_count{0};
      };
      const JNINativeMethod m[] = {
          {const_cast<char*>("nCreateObserver"),
           const_cast<char*>("(Ljava/lang/ref/WeakReference;Z)J"),
           reinterpret_cast<void*>(
               +[](JNIEnv*, jclass, jobject, jboolean) -> jlong {
                 return reinterpret_cast<jlong>(new AclVirtualLightRef());
               })},
          {const_cast<char*>("nGetNextBuffer"), const_cast<char*>("(J[J)I"),
           reinterpret_cast<void*>(
               +[](JNIEnv*, jclass, jlong, jlongArray) -> jint { return -1; })},
      };
      if (env->RegisterNatives(hro, m, 2) == JNI_OK)
        log::i(kTag,
               "android.graphics.HardwareRendererObserver stubbed (no hwui "
               "frame metrics)");
      env->DeleteLocalRef(hro);
    }
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    // android.graphics.HardwareRenderer.nAddObserver/nRemoveObserver —
    // View.addFrameMetricsListener (reached via WebView's WindowAndroid during
    // dispatchAttachedToWindow) registers a frame-metrics observer with the
    // render proxy. libhwui is dropped, so these are unbound and the
    // UnsatisfiedLinkError aborts dispatchAttachedToWindow — leaving the WHOLE
    // view tree (incl. the WebView) not-attached-to-window, which forces
    // WebView into the software draw path (its OnDrawHardware gate is
    // `is_hardware_accelerated && attached_to_window()`). No-op them: a4l has
    // no hwui frame timeline to observe, and the observer object is inert.
    if (jclass hr =
            find_class_optional(env, "android/graphics/HardwareRenderer")) {
      const JNINativeMethod m[] = {
          {const_cast<char*>("nAddObserver"), const_cast<char*>("(JJ)V"),
           reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong, jlong) {})},
          {const_cast<char*>("nRemoveObserver"), const_cast<char*>("(JJ)V"),
           reinterpret_cast<void*>(+[](JNIEnv*, jclass, jlong, jlong) {})},
      };
      if (env->RegisterNatives(hr, m, 2) == JNI_OK)
        log::i(kTag,
               "android.graphics.HardwareRenderer.nAddObserver/nRemoveObserver "
               "stubbed");
      // PixelCopy.request(Surface or SurfaceView, Bitmap, ...) copies what a
      // Surface shows into a Bitmap through nCopySurfaceInto, and hands its
      // listener the result code. Unbound, the request threw
      // UnsatisfiedLinkError in the caller: Spotify 9 asks for a video
      // surface's picture while it binds a list row, and the list's layout
      // ended there. a4l does not read a Surface's frame back yet, so the
      // request is answered, with PixelCopy.ERROR_UNKNOWN (1): the listener is
      // told no copy was made, and the Bitmap is left as it was. Registered
      // alone, so a framework without it keeps the two above.
      const JNINativeMethod copy = {
          const_cast<char*>("nCopySurfaceInto"),
          const_cast<char*>("(Landroid/view/Surface;IIIIJ)I"),
          reinterpret_cast<void*>(+[](JNIEnv*, jclass, jobject, jint, jint,
                                      jint, jint,
                                      jlong) -> jint { return 1; })};
      if (env->RegisterNatives(hr, &copy, 1) != JNI_OK &&
          env->ExceptionCheck() == JNI_TRUE)
        env->ExceptionClear();
      env->DeleteLocalRef(hr);
    }
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    // android.media.MediaDrm, with no scheme: what a device without a DRM
    // plugin answers. An app that asks goes on without protected video.
    if (jclass drm = find_class_optional(env, "android/media/MediaDrm")) {
      const JNINativeMethod m[] = {
          {const_cast<char*>("native_init"), const_cast<char*>("()V"),
           reinterpret_cast<void*>(+[](JNIEnv*, jclass) {})},
          {const_cast<char*>("native_setup"),
           const_cast<char*>("(Ljava/lang/Object;[BLjava/lang/String;)V"),
           reinterpret_cast<void*>(+[](JNIEnv* e, jobject, jobject, jbyteArray,
                                       jstring) {
             if (jclass x =
                     e->FindClass("android/media/UnsupportedSchemeException"))
               e->ThrowNew(x, "a4l has no DRM scheme");
           })},
          {const_cast<char*>("isCryptoSchemeSupportedNative"),
           const_cast<char*>("([BLjava/lang/String;I)Z"),
           reinterpret_cast<void*>(
               +[](JNIEnv*, jclass, jbyteArray, jstring, jint) -> jboolean {
                 return JNI_FALSE;
               })},
          {const_cast<char*>("getSupportedCryptoSchemesNative"),
           const_cast<char*>("()[B"),
           reinterpret_cast<void*>(+[](JNIEnv* e, jclass) -> jbyteArray {
             return e->NewByteArray(0);
           })},
          // The finalizer of one whose constructor threw calls this.
          {const_cast<char*>("native_release"), const_cast<char*>("()V"),
           reinterpret_cast<void*>(+[](JNIEnv*, jobject) {})}};
      env->RegisterNatives(drm, m, 5);
      env->DeleteLocalRef(drm);
    }
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    // android.media.AudioPortEventHandler.native_setup — audio_service
    // (com.ryanheise.audioservice) registers an AudioDeviceCallback during
    // Flutter plugin registration, which inits an AudioPortEventHandler whose
    // native_setup the host libandroid_runtime (no audio HAL) doesn't provide.
    // The UnsatisfiedLinkError makes the WHOLE GeneratedPluginRegistrant throw
    // (Flutter catches it), so audio_service never registers its method channel
    // — and the app's Dart main() then awaits AudioService.init() forever,
    // never reaching runApp(), so no frame is ever scheduled (measured:
    // FlutterJNI.asyncWaitForVsync is never called). No-op it so registration
    // completes.
    if (jclass ape =
            find_class_optional(env, "android/media/AudioPortEventHandler")) {
      const JNINativeMethod m = {
          const_cast<char*>("native_setup"),
          const_cast<char*>("(Ljava/lang/Object;)V"),
          reinterpret_cast<void*>(+[](JNIEnv*, jobject, jobject) {})};
      if (env->RegisterNatives(ape, &m, 1) == JNI_OK)
        log::i(kTag,
               "android.media.AudioPortEventHandler.native_setup -> acl no-op "
               "(audio_service)");
      env->DeleteLocalRef(ape);
    }
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    // AudioManager.registerAudioDeviceCallback (next in the same audio_service
    // chain) enumerates audio ports via
    // AudioSystem.listAudioPorts/listAudioPatches — device-only natives. Report
    // the speaker and the microphone (list_audio_ports) and no patches, with
    // matching port/patch generations so updateAudioPortCache's retry loop
    // exits.
    if (jclass as = find_class_optional(env, "android/media/AudioSystem")) {
      const auto no_patches =
          +[](JNIEnv* e, jclass, jobject, jintArray gen) -> jint {
        if (gen != nullptr && e->GetArrayLength(gen) >= 1) {
          jint one = 1;
          e->SetIntArrayRegion(gen, 0, 1, &one);
        }
        return 0;  // AudioManager.SUCCESS
      };
      const JNINativeMethod m[] = {
          {const_cast<char*>("listAudioPorts"),
           const_cast<char*>("(Ljava/util/ArrayList;[I)I"),
           reinterpret_cast<void*>(list_audio_ports)},
          {const_cast<char*>("listAudioPatches"),
           const_cast<char*>("(Ljava/util/ArrayList;[I)I"),
           reinterpret_cast<void*>(no_patches)},
          // AudioManager.isWiredHeadsetOn / isBluetoothA2dpOn ask per device
          // type. a4l plays through the host's default sink and tracks no
          // headset or Bluetooth device: DEVICE_STATE_UNAVAILABLE (0).
          {const_cast<char*>("getDeviceConnectionState"),
           const_cast<char*>("(ILjava/lang/String;)I"),
           reinterpret_cast<void*>(
               +[](JNIEnv*, jclass, jint, jstring) -> jint { return 0; })},
      };
      if (env->RegisterNatives(as, m, 3) == JNI_OK)
        log::i(kTag,
               "android.media.AudioSystem.listAudioPorts -> a speaker and a "
               "microphone");
      env->DeleteLocalRef(as);
    }
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    populate_system_properties(env);
    load_system_resources(env);
    register_no_binder(env);
    register_no_incremental(env);
    register_systemproperties_override(
        env);  // neutralize the device-only fast-property abort
    bootstrap_host_env(env);
    load_acl_graphics(env);
    load_acl_gles(
        env);  // android.opengl.GLES20/GLES30 natives (GLSurfaceView path)
    load_acl_egl10(env);  // com.google.android.gles_jni.EGLImpl natives
                          // (GLSurfaceView path)
    // Seed default typefaces now that the graphics Font/Typeface natives are
    // registered (the system font map isn't pushed to a standalone run).
    if (jclass boot =
            find_class_optional(env, "org/acl/internal/HostBootstrap");
        boot != nullptr) {
      if (jmethodID m = env->GetStaticMethodID(boot, "seedTypefaces", "()V"))
        env->CallStaticVoidMethod(boot, m);
      if (env->ExceptionCheck() == JNI_TRUE)
        env->ExceptionClear();
      env->DeleteLocalRef(boot);
    }
    // Bind android.net.ConnectivityManager (a4l clean-room shim on the boot
    // classpath) to the svc/net host connectivity backend
    // (systemd-networkd/NetworkManager/ConnMan). This and the bindings below
    // are made without sdbus-c++ too; the backends are then their offline
    // ones.
    acl::net::register_connectivity_natives(env);
    acl::net::register_wifi_natives(env);
    // Bind org.acl.internal.NotifyBridge (INotificationManager translation) to
    // the svc/notify host backend (org.freedesktop.Notifications).
    acl::notify::register_notify_natives(env);
    // Bind org.acl.internal.MprisBridge (the app's MediaSession) to the
    // svc/mpris host backend (an MPRIS player on the session bus).
    acl::mpris::register_mpris_natives(env);
    // Bind org.acl.internal.BatteryBridge (ACTION_BATTERY_CHANGED extras) to
    // the svc/battery host power backend (org.freedesktop.UPower).
    acl::battery::register_battery_natives(env);
    // Bind org.acl.internal.ModemBridge (TelephonyManager's answers) to the
    // svc/modem host backend (ModemManager).
    acl::modem::register_modem_natives(env);
    acl::power::register_power_natives(env);
    acl::keystore::register_keystore_natives(
        env);  // AndroidKeyStore material -> Secret Service
    acl::nsd::register_nsd_natives(env);
    acl::share::register_share_natives(
        env);  // Share a URL -> xdg-desktop-portal OpenURI
    // Bind org.acl.internal.BluetoothBridge (android.bluetooth.* shims) to the
    // svc/bluetooth host BlueZ backend (org.bluez).
    acl::bt::register_bt_natives(env);
    // Bind org.acl.internal.StorageBridge
    // (StorageManager/IStorageManager.getVolumeList) to the svc/storage host
    // UDisks2 backend (removable media).
    acl::storage::register_storage_natives(env);
    // Bind org.acl.internal.AclSensorManager to the svc/sensor hub (Linux IIO /
    // synthetic). No D-Bus dependency, so this is outside the sdbus block.
    acl::svc::sensor::register_sensor_natives(env);
    // android.hardware.Camera's cameras, from libcamera (none without it).
    acl::svc::camera::register_camera_natives(
        env,
        [pkg = config_.package_name] {
          return !pkg.empty() && acl::permission::device_allowed("camera", pkg);
        },
#if ACL_HAVE_GL
        surface_feed,
        [](JNIEnv* e, jobject st) {
          return surface_texture_feed(st_id_of(st_handle_of(e, st)));
        },
        [](JNIEnv* e, jobject s) { return camera_reader_feed(e, s); }
#else
        {}, {}, {}
#endif
    );
#if ACL_HAVE_GL
    register_camera_surface_natives(env);
    image_reader_set_texture_size([](JNIEnv* e, jlong native, int* w,
                                     int* h) -> bool {
      jobject texture = nullptr;
      {
        std::lock_guard<std::mutex> lk(g_st_gl_mtx);
        if (const auto it = g_st_weak_by_surface.find(native);
            it != g_st_weak_by_surface.end())
          texture = e->NewLocalRef(it->second);
      }
      if (texture == nullptr)
        return false;  // none, or it has gone since
      const auto size = st_default_size();
      const bool ok = size != nullptr && size(st_handle_of(e, texture), w, h);
      e->DeleteLocalRef(texture);
      return ok;
    });
#endif
    // Bind org.acl.internal.AclLocationManager to the svc/location hub (host
    // GeoClue2 over D-Bus when built with sdbus-c++, else a synthetic fixed
    // point). The GeoClue2 source is gated inside the module, so registration
    // itself is unconditional (the synthetic/null source always builds).
    acl::svc::location::register_location_natives(env);
    // Bind org.acl.internal.HostPermissions to svc/permission (the desktop's
    // permission store). Its D-Bus half is gated inside the module too.
    acl::permission::register_permission_natives(env);
#if ACL_HAVE_PIPEWIRE || ACL_HAVE_ALSA
    // Bind org.acl.internal.AudioBridge (AudioManager master volume) to the
    // host PipeWire default sink, or to an ALSA mixer control where audio
    // goes to ALSA.
    acl::audio::register_audio_natives(env);
#endif
#if ACL_HAVE_VULKAN && ACL_HAVE_WCS
    // Bind org.acl.internal.PresentDriver's native seam (the Looper-driven
    // present, approach A).
    register_present_driver_natives(env);
#endif
  }

  // The host's zone changing while the app runs (timedatectl, a desktop's
  // settings): the app follows it, when a4l chose the zone from the host's. Its
  // native code through bionic's TZ, a4l's own log through glibc's, and Java
  // through HostBootstrap, which tells the app as a device does. HostBootstrap
  // is looked up on the first change, on the watcher thread, so that nothing
  // here initializes it ahead of bootstrap_host_env.
  void watch_time_zone(JNIEnv* env) {
    static std::atomic<bool> started{false};
    const char* tz = std::getenv("TZ");
    if (!acl::runtime::time_zone_from_host() || tz == nullptr || *tz == '\0' ||
        started.exchange(true))
      return;
    JavaVM* vm = nullptr;
    env->GetJavaVM(&vm);
    const bool watching = acl::runtime::watch_host_time_zone(
        tz, [vm, boot = jclass{nullptr}, changed = jmethodID{nullptr},
             looked = false](const std::string& zone) mutable {
          // TZ is in glibc's environment from the start, so this replaces its
          // entry and the array is not reallocated under a reader.
          ::setenv("TZ", zone.c_str(), 1);
          ::tzset();
          acl::ndk::set_bionic_tz(zone);
          JNIEnv* jenv = nullptr;
          JavaVMAttachArgs args{JNI_VERSION_1_6,
                                const_cast<char*>("acl-time-zone"), nullptr};
          // The watcher thread stays attached: it lives as long as the app.
          if (vm == nullptr ||
              vm->AttachCurrentThreadAsDaemon(reinterpret_cast<void**>(&jenv),
                                              &args) != JNI_OK)
            return;
          if (!looked) {
            looked = true;
            if (jclass c = find_class_optional(
                    jenv, "org/acl/internal/HostBootstrap")) {
              changed = jenv->GetStaticMethodID(c, "hostTimeZoneChanged",
                                                "(Ljava/lang/String;)V");
              if (changed != nullptr)
                boot = static_cast<jclass>(jenv->NewGlobalRef(c));
              jenv->DeleteLocalRef(c);
            }
            if (jenv->ExceptionCheck() == JNI_TRUE)
              jenv->ExceptionClear();
          }
          if (boot == nullptr)
            return;  // no HostBootstrap: native code follows, Java keeps its
          if (jstring z = jenv->NewStringUTF(zone.c_str())) {
            jenv->CallStaticVoidMethod(boot, changed, z);
            jenv->DeleteLocalRef(z);
          }
          if (jenv->ExceptionCheck() == JNI_TRUE) {
            jenv->ExceptionDescribe();
            jenv->ExceptionClear();
          }
        });
    if (watching)
      log::i(kTag, "time zone: {}, following the host's changes", tz);
    else
      log::w(kTag, "time zone: cannot watch the host's; the app keeps {}", tz);
  }

  // Run a4l's host-ART runtime bootstrap (org.acl.internal.HostBootstrap.init)
  // if injected on the classpath: prepare the main Looper (any Activity/Handler
  // needs it) and seed a no-Binder ServiceManager. Runs on EVERY host-ART boot,
  // before app code, so the normal launcher-Activity flow (not just the
  // view-host demo) gets the environment.
  void bootstrap_host_env(JNIEnv* env) {
    if (jclass boot =
            find_class_optional(env, "org/acl/internal/HostBootstrap");
        boot != nullptr) {
      if (jmethodID init = env->GetStaticMethodID(boot, "init", "()V"))
        env->CallStaticVoidMethod(boot, init);
      if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionDescribe();
        env->ExceptionClear();
      }
      env->DeleteLocalRef(boot);
      log::i(kTag,
             "host bootstrap: main Looper + no-Binder ServiceManager ready");
      return;
    }
    // No a4l helper on the classpath means the REAL framework boot classpath
    // (P2.2/ADR-0008), where org.acl.internal.* legitimately does not exist.
    // The main Looper still has to be prepared — an Activity constructs
    // Handlers, and without it the app dies on "Can't create handler inside
    // thread ... that has not called Looper.prepare()" before reaching
    // onCreate. The framework prepares it itself on device
    // (ActivityThread.main); here a4l is the one standing in for
    // ActivityThread, so call the framework's own entry point.
    jclass looper = find_class_optional(env, "android/os/Looper");
    if (looper == nullptr)
      return;  // a shim classpath without Looper: nothing to prepare
    jmethodID get_main = env->GetStaticMethodID(looper, "getMainLooper",
                                                "()Landroid/os/Looper;");
    jmethodID prepare_main =
        env->GetStaticMethodID(looper, "prepareMainLooper", "()V");
    if (env->ExceptionCheck() == JNI_TRUE)
      env->ExceptionClear();
    if (get_main != nullptr && prepare_main != nullptr) {
      // prepareMainLooper throws if one already exists, so ask first rather
      // than lean on the throw.
      jobject existing = env->CallStaticObjectMethod(looper, get_main);
      if (env->ExceptionCheck() == JNI_TRUE)
        env->ExceptionClear();
      if (existing == nullptr) {
        env->CallStaticVoidMethod(looper, prepare_main);
        if (env->ExceptionCheck() == JNI_TRUE) {
          env->ExceptionDescribe();
          env->ExceptionClear();
        } else {
          log::i(kTag,
                 "host bootstrap: main Looper prepared (real framework "
                 "classpath)");
        }
      } else {
        env->DeleteLocalRef(existing);
      }
    }
    env->DeleteLocalRef(looper);
  }

  // a4l has no Binder (ADR-3): stub the ServiceManager entry point so the
  // framework's Binder path degrades gracefully instead of crashing with
  // UnsatisfiedLinkError. BinderInternal.getContextObject() → null makes
  // ServiceManager.getService() return null, and framework callers
  // (ViewConfiguration, WindowManagerGlobal, …) fall back to their no-service
  // defaults. The Java-visible Manager APIs are served by svc/, not Binder.
  // android.os.SystemProperties.native_find (the fast-property-access path)
  // LOG(FATAL)s on host
  // ("fast property access supported only on device",
  // android_os_SystemProperties.cpp:143). Override it to return 0 (prop not
  // found) so callers (SystemProperties.find()) fall back to the slow
  // native_get(name) path, which works on host. Must run after the
  // libandroid_runtime native floor (which binds the aborting one). Hit by
  // Flutter's FlutterLoader.startInitialization + ACRA. Install the bionic
  // NDK-loading path if configured (ACL_BIONIC_LINKER set). No-op otherwise, so
  // default runs keep ART's own nativeLoad. See ndk_native_load above +
  // docs/ndk-scope.md.
  // Without the bionic loader ART keeps its own nativeLoad, except that the
  // media classes still need the natives a4l has in place of libmedia_jni.
  // JVM_NativeLoad is what ART's nativeLoad calls; with no such symbol
  // nothing is changed.
  void register_supplement_native_load(JNIEnv* env) {
#if ACL_HAVE_JNI && ACL_HAVE_GL
    void* fn = ::dlsym(RTLD_DEFAULT, "JVM_NativeLoad");
    if (fn == nullptr) {
      if (void* h = ::dlopen("libopenjdkjvm.so", RTLD_NOW | RTLD_NOLOAD))
        fn = ::dlsym(h, "JVM_NativeLoad");
    }
    if (fn == nullptr)
      return;
    g_art_native_load = reinterpret_cast<JvmNativeLoadFn>(fn);
    if (jclass c = env->FindClass("java/lang/Runtime")) {
      JNINativeMethod m[] = {
          {const_cast<char*>("nativeLoad"),
           const_cast<char*>("(Ljava/lang/String;Ljava/lang/ClassLoader;Ljava/"
                             "lang/Class;)Ljava/lang/String;"),
           reinterpret_cast<void*>(&supplement_native_load)},
      };
      if (env->RegisterNatives(c, m, 1) != JNI_OK)
        env->ExceptionClear();
      env->DeleteLocalRef(c);
    } else {
      env->ExceptionClear();
    }
#else
    (void)env;
#endif
  }

  void register_ndk_loadlibrary_override(JNIEnv* env) {
#if ACL_HAVE_JNI
    const char* linker = std::getenv("ACL_BIONIC_LINKER");
    if (linker == nullptr || *linker == '\0') {
      register_supplement_native_load(env);
      return;
    }
    // Validate the config now (report a bad env at boot), but DON'T bootstrap
    // the bionic linker yet — bootstrapping is deferred to the first bionic .so
    // (ensure_ndk_rt), so it happens after load_system_resources rather than
    // corrupting it. from_env() picks up ACL_BIONIC_APP_LIBS too.
    acl::ndk::BionicConfig cfg = acl::ndk::BionicConfig::from_env();
    std::string why;
    if (!cfg.valid(&why)) {
      log::w(kTag, "NDK bionic loader unavailable: {}", why);
      return;
    }
    g_ndk_cfg = cfg;
    g_ndk_have_cfg = true;
    env->GetJavaVM(&g_ndk_vm);
    acl::ndk::set_looper_used_hook(&ndk_looper_used);
    // What the staged libaaudio.so plays through and libOpenSLES.so records
    // from.
    register_ndk_audio();
#if ACL_HAVE_GL
    // What the staged libmediandk.so's AImageReader reads from.
    install_ndk_image_readers(g_ndk_vm);
    // An app may draw into a view's window and load no media library.
    install_surface_windows(env);
#endif
    if (jclass c = env->FindClass("java/lang/Runtime")) {
      JNINativeMethod m[] = {
          {const_cast<char*>("nativeLoad"),
           const_cast<char*>("(Ljava/lang/String;Ljava/lang/ClassLoader;Ljava/"
                             "lang/Class;)Ljava/lang/String;"),
           reinterpret_cast<void*>(&ndk_native_load)},
      };
      if (env->RegisterNatives(c, m, 1) != JNI_OK)
        env->ExceptionClear();
      else
        log::i(kTag,
               "NDK bionic loader armed (Runtime.nativeLoad routed; linker "
               "bootstraps lazily)");
      env->DeleteLocalRef(c);
    } else {
      env->ExceptionClear();
    }
#else
    (void)env;
#endif
  }

  void register_systemproperties_override(JNIEnv* env) {
    if (jclass c = env->FindClass("android/os/SystemProperties")) {
      JNINativeMethod m[] = {
          {const_cast<char*>("native_find"),
           const_cast<char*>("(Ljava/lang/String;)J"),
           reinterpret_cast<void*>(
               +[](JNIEnv*, jclass, jstring) -> jlong { return 0; })},
      };
      if (env->RegisterNatives(c, m, 1) != JNI_OK)
        env->ExceptionClear();
      env->DeleteLocalRef(c);
    } else {
      env->ExceptionClear();
    }
  }

  // No incremental file system: no APK here is on one. The framework's APK
  // certificate reader (ApkSignatureVerifier) asks for a file's v4 signature
  // from IncFS before it looks for any other; with no native behind the ask
  // it ended in an UnsatisfiedLinkError, and a4l had no certificates to give
  // an app (PackageInfo.signatures, hasSigningCertificate). Each method is
  // registered alone: one a framework lacks must not take the other with it.
  void register_no_incremental(JNIEnv* env) {
    jclass c = env->FindClass("android/os/incremental/IncrementalManager");
    if (c == nullptr) {
      env->ExceptionClear();
      return;
    }
    const JNINativeMethod m[] = {
        {const_cast<char*>("nativeUnsafeGetFileSignature"),
         const_cast<char*>("(Ljava/lang/String;)[B"),
         reinterpret_cast<void*>(
             +[](JNIEnv*, jclass, jstring) -> jbyteArray { return nullptr; })},
        {const_cast<char*>("nativeIsIncrementalPath"),
         const_cast<char*>("(Ljava/lang/String;)Z"),
         reinterpret_cast<void*>(
             +[](JNIEnv*, jclass, jstring) -> jboolean { return JNI_FALSE; })},
        // Asked where the whole APK is verified, not only its certificates
        // read.
        {const_cast<char*>("nativeIsIncrementalFd"), const_cast<char*>("(I)Z"),
         reinterpret_cast<void*>(
             +[](JNIEnv*, jclass, jint) -> jboolean { return JNI_FALSE; })},
    };
    for (const JNINativeMethod& one : m) {
      if (env->RegisterNatives(c, &one, 1) != JNI_OK)
        env->ExceptionClear();
    }
    env->DeleteLocalRef(c);
  }

  void register_no_binder(JNIEnv* env) {
    if (jclass c = env->FindClass("com/android/internal/os/BinderInternal")) {
      JNINativeMethod m[] = {
          {const_cast<char*>("getContextObject"),
           const_cast<char*>("()Landroid/os/IBinder;"),
           reinterpret_cast<void*>(
               +[](JNIEnv*, jclass) -> jobject { return nullptr; })},
      };
      if (env->RegisterNatives(c, m, 1) != JNI_OK)
        env->ExceptionClear();
      env->DeleteLocalRef(c);
    } else {
      env->ExceptionClear();
    }
    // android.os.Binder identity statics: no Binder, so every call is made
    // in the process and the caller is the process itself, as it is on
    // Android for a call that does not cross one. The uid and pid are the
    // ones Process.myUid() and myPid() give; a service that checks a caller's
    // package against its uid compares the two.
    //
    // The identity and StrictMode natives are @CriticalNative in Binder.java:
    // ART passes the declared arguments and nothing else, no JNIEnv and no
    // class. A function that takes those two reads its arguments from the
    // wrong registers (tools/audit-native-abi.py checks every table for
    // this).
    // With the host layer, org.acl.internal.AclOs gives Java an application
    // uid in place of the real one, by java_uid's rule.
    if (jclass os = env->FindClass("org/acl/internal/AclOs")) {
      g_java_uid = java_uid(::getuid());
      env->DeleteLocalRef(os);
    } else {
      env->ExceptionClear();
      g_java_uid = static_cast<jint>(::getuid());
    }
    if (jclass c = env->FindClass("android/os/Binder")) {
      JNINativeMethod m[] = {
          // The caller of the call this thread answers, or the process
          // itself (see t_calling_identity). clearCallingIdentity returns
          // the identity and makes the caller the process;
          // restoreCallingIdentity puts one back, as on Android.
          {const_cast<char*>("getCallingUid"), const_cast<char*>("()I"),
           reinterpret_cast<void*>(+[]() -> jint {
             const std::int64_t id = t_calling_identity;
             return id < 0 ? g_java_uid.load()
                           : static_cast<jint>(static_cast<std::uint64_t>(id) >>
                                               32);
           })},
          {const_cast<char*>("getCallingPid"), const_cast<char*>("()I"),
           reinterpret_cast<void*>(+[]() -> jint {
             const std::int64_t id = t_calling_identity;
             return id < 0 ? static_cast<jint>(::getpid())
                           : static_cast<jint>(id & 0xffffffff);
           })},
          // getCallingUidOrThrow asks this first: Play services' games
          // module does, for each call it answers.
          {const_cast<char*>("isDirectlyHandlingTransaction"),
           const_cast<char*>("()Z"), reinterpret_cast<void*>(+[]() -> jboolean {
             return binder_answering() ? JNI_TRUE : JNI_FALSE;
           })},
          {const_cast<char*>("clearCallingIdentity"), const_cast<char*>("()J"),
           reinterpret_cast<void*>(+[]() -> jlong {
             const std::int64_t id = t_calling_identity;
             t_calling_identity = -1;
             return id;
           })},
          {const_cast<char*>("restoreCallingIdentity"),
           const_cast<char*>("(J)V"), reinterpret_cast<void*>(+[](jlong id) {
             t_calling_identity = id < 0 ? -1 : id;
           })},
          // Which parts of a device (system, vendor) a Binder may be passed
          // between. There are none here to keep apart. The stub of a vendor
          // interface calls the first as it is made: SEService, for a secure
          // element, has one.
          {const_cast<char*>("markVintfStability"), const_cast<char*>("()V"),
           reinterpret_cast<void*>(+[](JNIEnv*, jobject) {})},
          {const_cast<char*>("forceDowngradeToSystemStability"),
           const_cast<char*>("()V"),
           reinterpret_cast<void*>(+[](JNIEnv*, jobject) {})},
          // Binder object construction (getNativeBBinderHolder) → a non-null
          // sentinel (the NativeAllocationRegistry rejects null). A Binder with
          // no native backing: framework client stubs (e.g.
          // IAccessibilityManagerClient) construct fine; they only fail if
          // actually transacted, which has no service to reach anyway. The
          // no-op finalizer below never frees the shared sentinel.
          {const_cast<char*>("getNativeBBinderHolder"),
           const_cast<char*>("()J"),
           reinterpret_cast<void*>(+[](JNIEnv*, jclass) -> jlong {
             static int holder = 0;
             return reinterpret_cast<jlong>(&holder);
           })},
          // The NativeAllocationRegistry finalizer for a Binder holder → a
          // no-op free (the holder is 0, so there is nothing to free).
          {const_cast<char*>("getNativeFinalizer"), const_cast<char*>("()J"),
           reinterpret_cast<void*>(+[](JNIEnv*, jclass) -> jlong {
             return reinterpret_cast<jlong>(
                 static_cast<void (*)(void*)>(+[](void*) {}));
           })},
          // Called from MessageQueue.next on background looper threads (no
          // Binder to flush).
          {const_cast<char*>("flushPendingCommands"), const_cast<char*>("()V"),
           reinterpret_cast<void*>(+[](JNIEnv*, jclass) {})},
          // StrictMode thread policy rides in the Binder thread-local
          // (device-side it maps to the driver). No Binder → keep it in a
          // process-local slot so set/get round-trips. With the JNI shape
          // this stored whatever was in the third argument register, and
          // StrictMode then read that back as the thread's policy mask.
          {const_cast<char*>("setThreadStrictModePolicy"),
           const_cast<char*>("(I)V"), reinterpret_cast<void*>(+[](jint policy) {
             g_strict_mode_policy = policy;
           })},
          {const_cast<char*>("getThreadStrictModePolicy"),
           const_cast<char*>("()I"), reinterpret_cast<void*>(+[]() -> jint {
             return g_strict_mode_policy;
           })},
      };
      if (env->RegisterNatives(c, m, sizeof(m) / sizeof(m[0])) != JNI_OK)
        env->ExceptionClear();
      env->DeleteLocalRef(c);
    } else {
      env->ExceptionClear();
    }
    // android.os.Process thread ops touch device-only natives on background
    // HandlerThreads (e.g. SharedPreferences' queued-work looper). No-op them
    // so those threads don't crash.
    if (jclass c = env->FindClass("android/os/Process")) {
      JNINativeMethod m[] = {
          {const_cast<char*>("setThreadPriority"), const_cast<char*>("(I)V"),
           reinterpret_cast<void*>(+[](JNIEnv*, jclass, jint) {})},
          {const_cast<char*>("setThreadPriority"), const_cast<char*>("(II)V"),
           reinterpret_cast<void*>(+[](JNIEnv*, jclass, jint, jint) {})},
          // getThreadPriority(tid) is missing here, so callers hit
          // UnsatisfiedLinkError and their thread dies — GMS Measurement
          // (Firebase Analytics) spawns a pool that all died this way, churning
          // worker threads during startup. Return THREAD_PRIORITY_DEFAULT (0),
          // consistent with the no-op setter (a4l doesn't reprioritize app
          // threads).
          {const_cast<char*>("getThreadPriority"), const_cast<char*>("(I)I"),
           reinterpret_cast<void*>(
               +[](JNIEnv*, jclass, jint) -> jint { return 0; })},
      };
      if (env->RegisterNatives(c, m, 3) != JNI_OK)
        env->ExceptionClear();
      env->DeleteLocalRef(c);
    } else {
      env->ExceptionClear();
    }
    register_process_proc_natives(env);
    register_debug_heap_natives(env);
    log::i(kTag,
           "ART native floor: Binder/BinderInternal/Process stubbed (no "
           "Binder, ADR-3)");
  }

  // P2.4/V3 (render): load a4l's own android.graphics natives
  // (libacl_graphics_jni, built by Soong against Android's host libskia) and
  // register them. Unlike the host libandroid_runtime graphics umbrella (whose
  // layoutlib build compiles @CriticalNative natives with the wrong (env,clazz)
  // signature → ABI crash), a4l's natives use the DEVICE convention, matching
  // the framework's @CriticalNative that host ART honors. So real
  // android.graphics.Bitmap/Canvas/Paint execute on our (Android's) Skia.
  // Opt-in via ACL_ART_GRAPHICS_LIB (path to libacl_graphics_jni.so);
  // best-effort.
  // Whether a JNI library Soong built is from the sources this a4l was built
  // beside (runtime/jni_stamp.h). An older one loads and runs with whatever
  // a4l asks of it by name quietly missing, so say so: once, as a warning.
  // ACL_JNI_STAMP=strict makes it a refusal, and a4l stops.
  static bool check_jni_stamp(void* handle,
                              const char* kind,
                              const char* stamp_fn,
                              const char* lib) {
    auto fn = reinterpret_cast<const char* (*)()>(::dlsym(handle, stamp_fn));
    const JniStampVerdict v =
        jni_stamp_judge(kind, fn != nullptr ? fn() : nullptr);
    if (v == JniStampVerdict::Match) {
      log::d(kTag, "acl {}: {} is from this a4l's sources", kind, lib);
      return true;
    }
    const char* strict_env = std::getenv("ACL_JNI_STAMP");
    const bool strict =
        strict_env != nullptr && std::strcmp(strict_env, "strict") == 0;
    const std::string_view want = jni_stamp_expected(kind);
    if (v == JniStampVerdict::Unstamped) {
      log::w(kTag,
             "acl {}: {} has no source stamp: it is from before a4l stamped "
             "its JNI libraries, or is not one. Expected {}. Run "
             "tools/sync-aosp-jni.sh and rebuild it.",
             kind, lib, want);
    } else {
      // Valid here: jni_stamp_judge has checked it is 64 hex digits.
      log::w(kTag,
             "acl {}: {} was built from other sources than this a4l "
             "(library {}, a4l {}). Parts may be missing. Run "
             "tools/sync-aosp-jni.sh and rebuild it.",
             kind, lib, std::string_view(fn(), 64), want);
    }
    if (strict) {
      // Not to go on without the library: the app would start and then fail
      // on the first class that needs it, far from the reason.
      log::e(kTag, "acl {}: refused (ACL_JNI_STAMP=strict); stopping", kind);
      shutdown::exit_now(3);
    }
    return true;
  }

  void load_acl_graphics(JNIEnv* env) {
    const char* lib = std::getenv("ACL_ART_GRAPHICS_LIB");
    if (lib == nullptr || *lib == '\0')
      return;
    void* h = ::dlopen(lib, RTLD_NOW | RTLD_GLOBAL);
    if (h == nullptr) {
      const char* e = ::dlerror();
      log::w(kTag, "acl graphics: dlopen({}) failed: {}", lib, e ? e : "?");
      return;
    }
    if (!check_jni_stamp(h, "graphics", "acl_graphics_jni_stamp", lib))
      return;
    auto reg = reinterpret_cast<jint (*)(JNIEnv*)>(
        ::dlsym(h, "register_acl_graphics"));
    if (reg == nullptr) {
      log::w(kTag, "acl graphics: register_acl_graphics not found in {}", lib);
      return;
    }
    const jint rc = reg(env);
    if (env->ExceptionCheck() || rc != JNI_OK) {
      env->ExceptionClear();
      log::w(kTag, "acl graphics: registration failed (rc={})", rc);
      return;
    }
    log::i(kTag,
           "acl graphics: android.graphics natives registered on Android host "
           "Skia "
           "(Bitmap/Canvas/Paint)");
    // The NDK's AImageDecoder, for an app's native code.
    if (auto codec = reinterpret_cast<const acl_image_codec_ops* (*)()>(
            ::dlsym(h, "acl_graphics_image_codec")))
      ndk::set_image_codec_ops(codec());
#if ACL_HAVE_GL
    // A SurfaceTexture's frame in the app's own GL (updateTexImage binds it
    // to the app's external texture): graphics_jni holds the frame, a4l has
    // the EGL to bind it with.
    using StGlBindFn =
        void* (*)(int, int, std::uint32_t, std::uint32_t, std::uint32_t,
                  std::uint32_t, std::uint32_t, std::uint64_t);
    using StGlUnbindFn = void (*)(void*);
    if (auto set_hooks = reinterpret_cast<void (*)(StGlBindFn, StGlUnbindFn)>(
            ::dlsym(h, "acl_graphics_set_st_gl_hooks")))
      set_hooks(&gfx::st_gl_bind, &gfx::st_gl_unbind);
    // The same for a decoder's frame as it is (YUV, every plane).
    if (auto set_yuv =
            reinterpret_cast<void (*)(void* (*)(int, const AclStYuvFrame*))>(
                ::dlsym(h, "acl_graphics_set_st_gl_yuv_hook")))
      set_yuv(&gfx::st_gl_bind_yuv);
#endif
    // AssetManager.openFd: the host/layoutlib libandroid_runtime stubs
    // nativeOpenAssetFd/ nativeOpenNonAssetFd ("Implement me"). Override them
    // with a4l's real impl (same libandroidfw this lib links) so openFd returns
    // a real fd — libGDX Pixmap length()/AssetFileDescriptor,
    // SoundPool/MediaPlayer AssetFileDescriptor sources, etc.
    if (auto reg_fd = reinterpret_cast<jint (*)(JNIEnv*)>(
            ::dlsym(h, "register_acl_asset_fd"))) {
      if (reg_fd(env) == JNI_OK && !env->ExceptionCheck())
        log::i(kTag,
               "acl asset: AssetManager.openFd natives registered (host "
               "layoutlib stub replaced)");
      else
        env->ExceptionClear();
    }
    // Font seam: bind org.acl.internal.HostBootstrap.nTypefaceFromPath to the
    // graphics lib's acl_typeface_from_path (SkTypeface::MakeFromFile), so
    // seedTypefaces can load distinct system families (sans/serif/monospace)
    // from real font files without the framework's unavailable createFromFile /
    // @CriticalNative Font$Builder path. See docs/font-scope.md.
    g_acl_typeface_from_path = reinterpret_cast<jlong (*)(const char*)>(
        ::dlsym(h, "acl_typeface_from_path"));
    if (g_acl_typeface_from_path != nullptr) {
      if (jclass boot =
              find_class_optional(env, "org/acl/internal/HostBootstrap");
          boot != nullptr) {
        JNINativeMethod m[] = {
            {const_cast<char*>("nTypefaceFromPath"),
             const_cast<char*>("(Ljava/lang/String;)J"),
             reinterpret_cast<void*>(+[](JNIEnv* e, jclass,
                                         jstring jp) -> jlong {
               if (g_acl_typeface_from_path == nullptr || jp == nullptr)
                 return 0;
               const char* p = e->GetStringUTFChars(jp, nullptr);
               const jlong hnd = p != nullptr ? g_acl_typeface_from_path(p) : 0;
               if (p != nullptr)
                 e->ReleaseStringUTFChars(jp, p);
               return hnd;
             })},
        };
        if (env->RegisterNatives(boot, m, 1) != JNI_OK)
          env->ExceptionClear();
        env->DeleteLocalRef(boot);
      } else {
        env->ExceptionClear();
      }
    }
    graphics_ops_check(env);
    graphics_present_demo(env);
    graphics_view_demo(env);
  }

  // GLSurfaceView Stage 2b: load a4l's android.opengl.GLES10/11/20/30 natives
  // (libacl_gles_jni, AOSP's glgen passthrough built by Soong) and register
  // them onto the framework classes. The gl* calls bind to the host Mesa
  // libGLESv2 a4l already loads (RTLD_GLOBAL via gfx/gl_egl) — the same GL
  // context the EGLImpl JNI makes current. Opt-in via ACL_ART_GLES_LIB (path to
  // libacl_gles_jni.so); best-effort. A GLSurfaceView app's GLThread issues
  // these once it has an EGL context+surface
  // (com.google.android.gles_jni.EGLImpl, Stage 2a) current.
  void load_acl_gles(JNIEnv* env) {
    const char* lib = std::getenv("ACL_ART_GLES_LIB");
    if (lib == nullptr || *lib == '\0')
      return;
    // The vendor lib leaves its gl*/egl* calls undefined (the AOSP host sysroot
    // has no Mesa), so bring the system Mesa GLESv2/EGL into the process'
    // GLOBAL scope FIRST — the vendor lib's undefined gl* then bind to them,
    // and they're the same GL that gfx/gl_egl (the EGLImpl context) uses.
    // Best-effort: if absent, the vendor dlopen below fails loudly.
    ::dlopen("libEGL.so.1", RTLD_NOW | RTLD_GLOBAL);
    void* mesa_gles = ::dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_GLOBAL);
    ::dlopen("libGLESv1_CM.so.1",
             RTLD_NOW | RTLD_GLOBAL);  // for GLES10, GLES11 and GL10
    // RTLD_LAZY (not NOW): GLImpl's glgen table references the full GLES1 OES
    // surface (glDrawTexfOES, glColorPointerBounds, …) that desktop Mesa
    // doesn't export, but a GL20 app never calls them — lazy binding leaves
    // them unresolved harmlessly instead of failing load.
    void* h = ::dlopen(lib, RTLD_LAZY | RTLD_GLOBAL);
    if (h == nullptr) {
      const char* e = ::dlerror();
      log::w(kTag, "acl gles: dlopen({}) failed: {}", lib, e ? e : "?");
      return;
    }
    if (!check_jni_stamp(h, "gles", "acl_gles_jni_stamp", lib))
      return;
    auto reg =
        reinterpret_cast<jint (*)(JNIEnv*)>(::dlsym(h, "register_acl_gles"));
    if (reg == nullptr) {
      log::w(kTag, "acl gles: register_acl_gles not found in {}", lib);
      return;
    }
    const jint rc = reg(env);
    if (env->ExceptionCheck() || rc != JNI_OK) {
      env->ExceptionClear();
      log::w(kTag, "acl gles: registration failed (rc={})", rc);
      return;
    }
    log::i(
        kTag,
        "acl gles: android.opengl.GLES10/11/20/30 natives registered on host "
        "Mesa");
    // GL-context %fs-bridging: fill the gles lib's routing bridge with the REAL
    // host Mesa gl* pointers from the Mesa handle (a plain dlsym would find the
    // RTLD_GLOBAL wrappers and recurse). The wrappers (acl_gles_route.c) route
    // each gl* to the app's native-GL donor %fs when the thread is
    // donor-routed, so a mixed Java-EGL/native-GL app's Java GL shares the
    // native GL's context.
    if (mesa_gles != nullptr) {
      auto* bridge = static_cast<void**>(::dlsym(h, "acl_gles_bridge"));
      auto* names =
          static_cast<const char* const*>(::dlsym(h, "acl_gles_bridge_names"));
      auto* count = static_cast<int*>(::dlsym(h, "acl_gles_bridge_count"));
      if (bridge != nullptr && names != nullptr && count != nullptr) {
        int filled = 0;
        for (int i = 0; i < *count; ++i)
          if ((bridge[i] = ::dlsym(mesa_gles, names[i])) != nullptr)
            ++filled;
        log::i(
            kTag,
            "acl gles: GL route bridge filled {}/{} gl* (donor-%fs bridging)",
            filled, *count);
      }
    }
  }

  // GLSurfaceView Stage 2a: register com.google.android.gles_jni.EGLImpl on
  // host Mesa libEGL, over gfx::GlDevice. The EGL10 the app's GLThread drives
  // (eglGetDisplay/Initialize/Choose
  // Config/CreateContext/MakeCurrent/SwapBuffers) now runs. Two seams via
  // hooks: get_display returns the device's EGLDisplay (lazily created);
  // create_window_surface (Surface -> wl_surface) is Stage 3, so it reports the
  // gap for now. GL apps only — the device is created lazily on the first
  // eglGetDisplay, so non-GL apps pay nothing.
  void load_acl_egl10([[maybe_unused]] JNIEnv* env) {
#if ACL_GL_PRESENT
    g_gl_main_thread =
        std::this_thread::get_id();  // boot thread = app main/UI thread
    env->GetJavaVM(
        &g_present_vm);  // for the get_display in-place session creation
    g_present_app_id =
        config_.package_name.empty() ? "org.acl.app" : config_.package_name;
    gfx::AclEgl10Hooks hooks;
    hooks.get_display = [](void*) -> EGLDisplay {
      // The app's GLThread (NOT the main thread) blocks up to 10s for
      // present_glsurfaceview to publish the wayland device, so its context is
      // created on the SAME device as its window surface (else eglMakeCurrent
      // EGL_BAD_MATCH). The main thread's checkGL20 probe never blocks (present
      // only runs after onCreate) — it takes the headless gbm fallback below.
      if (acl_view_tree_present()) {
        // The app's views are what is on the toplevel. A session a library's
        // own EGL made in place before the present was chosen (a WebView's
        // start-up does) is not where this app's GL view draws.
      } else if (std::this_thread::get_id() != g_gl_main_thread) {
        std::unique_lock<std::mutex> lk(g_gl_session.mtx);
        // Wake as soon as EITHER a GLSurfaceView session is published (ready)
        // OR a4l commits to Skia present (no_gl_session) — the latter means no
        // session is coming, so a TextureView producer stops waiting and takes
        // the gbm fallback below instead of blocking the full 10s.
        g_gl_session.cv.wait_for(lk, std::chrono::seconds(10), [] {
          return g_gl_session.ready || g_gl_session.no_gl_session;
        });
        if (g_gl_session.ready && g_gl_session.device != nullptr)
          return static_cast<EGLDisplay>(g_gl_session.device->egl_display());
      } else if (g_gl_session.device != nullptr) {
        return static_cast<EGLDisplay>(g_gl_session.device->egl_display());
      }
      // Headless gbm fallback: the checkGL20 probe, or an app that uses EGL
      // without a GLSurfaceView.
      gfx::GlDevice* gbm = acl_fallback_gbm_device();
      return gbm ? static_cast<EGLDisplay>(gbm->egl_display()) : EGL_NO_DISPLAY;
    };
    hooks.peek_display = [](void*) -> EGLDisplay {
      {
        // An app on the View-tree present has no GL window on its toplevel,
        // whatever session a library's own EGL set up before the present was
        // chosen (acl_view_tree_present).
        std::lock_guard<std::mutex> lk(g_gl_session.mtx);
        if (!g_gl_session.no_gl_session && g_gl_session.ready &&
            g_gl_session.device != nullptr)
          return static_cast<EGLDisplay>(g_gl_session.device->egl_display());
      }
      // A GL view under the view tree: its window is made on the fallback
      // device (make_gl_plane_surface).
      // Or there will be one: an app on the View-tree present sets its context
      // up before it has a view to draw into (a call's screen does), and its
      // window has to be on the display that context is on.
      if (acl_view_tree_present() ||
          (g_gl_plane.w.load() > 0 && g_gl_plane.h.load() > 0)) {
        if (gfx::GlDevice* gbm = acl_fallback_gbm_device())
          return static_cast<EGLDisplay>(gbm->egl_display());
      }
      return EGL_NO_DISPLAY;
    };
    hooks.create_window_surface = [](JNIEnv* env, jobject surface,
                                     EGLConfig config, const EGLint*,
                                     void*) -> EGLSurface {
      // A Surface made on a SurfaceTexture (a TextureView's, or one an engine
      // draws a small picture into) is that texture's producer. It is not the
      // view under the view tree: given that view's window, a second map an
      // app made on a TextureView took the first map's window from under it.
      // A window that is drawn into and not shown, for a Surface that is no
      // view's: a detached SurfaceTexture's, an ImageReader's.
      const auto unshown = [config]() -> EGLSurface {
        gfx::GlDevice* dev = acl_fallback_gbm_device();
        if (dev == nullptr)
          return EGL_NO_SURFACE;
        std::string err;
        auto win = dev->make_window(64, 64, nullptr, {}, &err, config);
        if (!win) {
          log::w(kTag, "egl10: a window for a Surface with no view failed: {}",
                 err);
          return EGL_NO_SURFACE;
        }
        auto* egl = static_cast<EGLSurface>(win->egl_surface());
        // With the windows off the plane: its context is bound where the
        // app's native GL looks, as the view's is (an engine asks GL for its
        // strings first, and a null one ends it), and its swaps are paced.
        {
          std::lock_guard<std::mutex> lk(g_gl_plane.mtx);
          g_gl_plane.retired.push_back(std::move(win));
        }
        log::i(kTag,
               "egl10: eglCreateWindowSurface on a Surface that is not a "
               "view's -> an offscreen window, not shown");
        return egl;
      };
      // A Surface made on a SurfaceTexture is known by what it holds, whether
      // or not an ImageReader has been made yet (the reader's own lookup
      // needs its natives registered, which an app with no ImageReader never
      // does).
      {
        jlong handle = 0;
        {
          std::lock_guard<std::mutex> lk(g_st_gl_mtx);
          if (const auto it = g_st_handle_by_surface.find(
                  image_reader_surface_native_object(env, surface));
              it != g_st_handle_by_surface.end())
            handle = it->second;
        }
        if (handle != 0)
          return make_st_producer_surface(handle, config);
      }
      // One from another process: that process shows what is drawn into it.
      if (const auto* remote = reinterpret_cast<const void*>(
              image_reader_surface_native_object(env, surface));
          remote_surface_is(remote))
        return static_cast<EGLSurface>(remote_surface_create_egl(
            remote, acl_fallback_gbm_device(), config));
      if (image_reader_queue_from_surface(env, surface) != nullptr)
        return unshown();
      // Route (a): the app's GLThread asks for a window surface on its
      // GLSurfaceView's Surface; for the fullscreen first cut there is one GL
      // surface = the toplevel wl_surface. Ignore the native_window jobject
      // identity and back it with the session's toplevel. Pass the app's chosen
      // `config` so the surface matches its context (eglMakeCurrent).
      if (acl_view_tree_present() || g_gl_session.device == nullptr ||
          (g_gl_session.wl_surface == nullptr && !g_gl_session.split)) {
        // No GL present session: the app is on the View-tree present, and
        // the surface is a SurfaceView's that sits under its other views.
        // That view's Surface holds a4l's token (HostBootstrap
        // .GL_PLANE_SURFACE). Any other is not the view's, and is not given
        // the view's window.
        constexpr jlong kGlPlaneSurface = 1;
        if (image_reader_surface_native_object(env, surface) != kGlPlaneSurface)
          return unshown();
        if (EGLSurface plane = make_gl_plane_surface(config);
            plane != EGL_NO_SURFACE)
          return plane;
        log::w(
            kTag,
            "egl10: eglCreateWindowSurface with no active GL present session");
        return EGL_NO_SURFACE;
      }
      // One wl_egl_window per toplevel wl_surface: drop any prior window before
      // backing a new surface, so a surface recreation never leaves two
      // wl_egl_windows on the wl_surface (which makes the new surface
      // EGL_BAD_SURFACE at eglMakeCurrent). See the native-egl hook below.
      std::lock_guard<std::mutex> lk(g_gl_session.mtx);
      g_gl_session.window.reset();
      std::string err;
      auto win = g_gl_session.split
                     ? make_split_gl_window(config, &err)
                     : g_gl_session.device->make_window(
                           g_gl_session.w, g_gl_session.h,
                           g_gl_session.wl_surface, {}, &err, config);
      if (!win) {
        log::w(kTag, "egl10: make_window failed: {}", err);
        return EGL_NO_SURFACE;
      }
      auto* egl = static_cast<EGLSurface>(win->egl_surface());
      g_gl_session.window = std::move(win);  // keep the wl_egl_window alive
      log::i(kTag, "egl10: eglCreateWindowSurface -> GL window on {}",
             g_gl_session.split ? "a gbm surface, presented by the broker"
                                : "acl's toplevel wl_surface");
      return egl;
    };
    hooks.create_surfacetexture_surface =
        [](JNIEnv* env, jobject surface_texture, EGLConfig config,
           const EGLint*, void*) -> EGLSurface {
      return make_st_producer_surface(st_handle_of(env, surface_texture),
                                      config);
    };
    hooks.swap_surfacetexture = [](void* egl_surface, void*) -> bool {
      // Java EGL10 swap path: the split child's window, a SurfaceView's
      // window under the view tree, or a producer.
      return split_gl_swap(egl_surface) ||
             gl_plane_swap(egl_surface, /*on_donor=*/false) ||
             remote_surface_swap(egl_surface, &acl_gl_run_on_donor) ||
             st_readback_and_swap(egl_surface);
    };
    // Surfaces whose context is bound where the app's native GL looks for
    // it: a producer's, a SurfaceView's window under the view tree, and the
    // GL present window of an app with native GL.
    hooks.is_surfacetexture_surface = [](void* egl_surface, void*) -> bool {
      if (is_gl_plane_surface(egl_surface) ||
          remote_surface_is_egl(egl_surface) ||
          is_gl_present_native_surface(egl_surface))
        return true;
      std::lock_guard<std::mutex> lk(g_st_gl_mtx);
      return g_st_gl_producers.find(egl_surface) != g_st_gl_producers.end();
    };
    // A pbuffer on the gbm platform, which has none: a gbm window of that
    // size that is never presented, on the device the config is from. That
    // is the fallback device for an app with no GLSurfaceView session (an
    // engine that sets up offscreen first), or a --split child's device.
    hooks.surface_destroyed = [](void* egl_surface, void*) {
      gl_session_surface_destroyed(egl_surface);
      reader_window_destroyed(egl_surface);
      gl_plane_surface_destroyed(egl_surface);
      remote_surface_egl_destroyed(egl_surface);
      st_surface_destroyed(egl_surface);
    };
    hooks.create_offscreen_surface = [](EGLDisplay display, EGLConfig config,
                                        int w, int h, void*) -> EGLSurface {
      if (w <= 0 || h <= 0 || w > 16384 || h > 16384)
        return EGL_NO_SURFACE;
      std::lock_guard<std::mutex> lk(g_gl_session.mtx);
      gfx::GlDevice* dev = nullptr;
      if (g_gl_session.device != nullptr &&
          g_gl_session.device->egl_display() == display) {
        dev = g_gl_session.device.get();
      } else if (gfx::GlDevice* gbm = acl_fallback_gbm_device();
                 gbm != nullptr && gbm->egl_display() == display) {
        dev = gbm;
      }
      if (dev == nullptr) {
        log::w(kTag,
               "egl10: eglCreatePbufferSurface on a display that is "
               "not a4l's");
        return EGL_NO_SURFACE;
      }
      std::string err;
      auto win = dev->make_window(w, h, nullptr, {}, &err, config);
      if (!win) {
        log::w(kTag, "egl10: offscreen {}x{} surface failed: {}", w, h, err);
        return EGL_NO_SURFACE;
      }
      auto* egl = static_cast<EGLSurface>(win->egl_surface());
      // Kept for the life of the process: the app destroys the EGLSurface
      // through Mesa, and an engine has one or two of these.
      static std::vector<std::unique_ptr<gfx::GlWindow>> keep;
      keep.push_back(std::move(win));
      log::i(kTag,
             "egl10: eglCreatePbufferSurface {}x{} -> offscreen gbm window "
             "(the gbm platform has no pbuffers)",
             w, h);
      return egl;
    };
    if (gfx::register_egl10(env, hooks) == JNI_OK)
      log::i(kTag,
             "egl10: EGLImpl registered (GLThread context + window-surface "
             "path live)");

    // android.opengl.EGL14 on host Mesa libEGL. media3/ExoPlayer's
    // PlaceholderSurface builds an off-screen pbuffer GL context through EGL14
    // during video-renderer init; without these natives EGL14.<clinit>
    // UnsatisfiedLinkErrors (No implementation for _nativeClassInit) and the
    // whole video decode path dies before it starts.
    if (gfx::register_egl14(env) == JNI_OK)
      log::i(kTag,
             "egl14: android.opengl.EGL14 registered (pbuffer/offscreen GL for "
             "video)");
    gfx::register_egl15(env);  // says what it lacks

    // Phase 3: back the app's NATIVE EGL (Flutter/Impeller, via the bionic
    // libEGL forwarders) with the SAME GL session as egl10 — a4l's wl_display
    // device + the app's wl_surface. Mirrors the two hooks above; runs under
    // the GL donor %fs, so the callbacks stay lock-light and TLS-free.
    acl::ndk::NativeGlHooks nhooks;
    nhooks.get_display = [](void*) -> void* {
      // Fast path: the present session is already published (nGlOpen ran, or a
      // prior get_display created it) — return its display.
      bool view_tree = false;
      {
        std::unique_lock<std::mutex> lk(g_gl_session.mtx);
        if (g_gl_session.ready && g_gl_session.device != nullptr)
          return static_cast<void*>(g_gl_session.device->egl_display());
        view_tree = g_gl_session.no_gl_session;
      }
      // The app is on the View-tree present, so no GL session is coming for
      // this engine: a Flutter screen an app opens from its own views. Its view
      // is a SurfaceView under the app's other views (GlPlane), and it draws on
      // the headless gbm device, as an engine that goes through Java EGL10
      // does. A session made in place here would put a second GL window on the
      // toplevel the view tree is drawn to.
      if (view_tree) {
        gfx::GlDevice* gbm = acl_fallback_gbm_device();
        return gbm != nullptr ? static_cast<void*>(gbm->egl_display())
                              : nullptr;
      }
      // The newer Flutter engine builds its GL environment AND rendering
      // surface SYNCHRONOUSLY on its raster thread DURING onCreate, while the
      // app main thread is blocked in the engine ctor — before a4l's
      // post-onCreate nGlOpen would publish the session. Blocking here then
      // deadlocks (the main thread can't reach nGlOpen). Since get_display is
      // only ever called by a native-EGL (Flutter) app, create the full wayland
      // session in place now; nGlOpen adopts it once the decor exists. The
      // wl_display's main event queue is dispatched by one thread at a time
      // (this roundtrip completes before runGl's Looper starts), and Mesa
      // drives its own queue from the raster thread's eglSwapBuffers — the same
      // split as the working post-onCreate path, so the creating thread does
      // not matter. A gbm fallback would not do — the engine's offscreen
      // surface needs a config from the real session device.
      if (g_present_vm != nullptr) {
        std::lock_guard<std::mutex> plk(g_pending_gl_mtx);
        if (g_pending_gl_session == nullptr) {
          const int w = svc::window().display_width(),
                    h = svc::window().display_height();
          log::i(kTag,
                 "native egl: get_display creating GL session in place ({}x{}) "
                 "to break the "
                 "engine onCreate<->nGlOpen deadlock",
                 w, h);
          g_pending_gl_session = create_gl_session_core(
              g_present_vm, w, h, g_present_app_id, g_present_app_id);
        }
        std::unique_lock<std::mutex> lk(g_gl_session.mtx);
        if (g_gl_session.ready && g_gl_session.device != nullptr)
          return static_cast<void*>(g_gl_session.device->egl_display());
        log::w(kTag,
               "native egl: get_display in-place session creation FAILED -> "
               "engine BAD_DISPLAY");
        return nullptr;
      }
      log::w(kTag,
             "native egl: get_display has no app JavaVM -> engine BAD_DISPLAY");
      return nullptr;
    };
    nhooks.create_window_surface = [](void*, void* cfg, void* window) -> void* {
      if (remote_surface_is(window))
        return remote_surface_create_egl(window, acl_fallback_gbm_device(),
                                         cfg);
      std::lock_guard<std::mutex> lk(g_gl_session.mtx);
      // An image reader's window is not the app's: Flutter draws into one while
      // a platform view is up. It has a surface of its own. So has that of a
      // SurfaceTexture, which a video player draws into for a TextureView
      // (TikTok's).
      if (int w = 0, h = 0; image_reader_window_size(window, &w, &h)) {
        const jlong st = st_handle_of_window(window);
        if (const auto size = st_default_size();
            st != 0 &&
            (size == nullptr || !size(st, &w, &h) || w <= 0 || h <= 0)) {
          // The app gave it no size. Android's is 1x1 then, and is the app's
          // to change after; here a window keeps its size.
          w = g_gl_session.w > 0 ? g_gl_session.w : 1080;
          h = g_gl_session.h > 0 ? g_gl_session.h : 1920;
        }
        if (w <= 0 || h <= 0)
          w = h = 1;  // the texture has gone: nobody sees what is drawn
        gfx::GlDevice* dev = g_gl_session.device != nullptr
                                 ? g_gl_session.device.get()
                                 : acl_fallback_gbm_device();
        // Linear, which whoever is given the pictures can import or read. The
        // driver's own choice may keep one in two planes (AMD's DCC), or have
        // no name.
        std::string err;
        auto win = dev != nullptr
                       ? dev->make_window(w, h, nullptr, {0}, &err,
                                          static_cast<EGLConfig>(cfg))
                       : nullptr;
        if (!win) {
          log::w(kTag,
                 "native egl: a {}x{} window for an ImageReader failed: {}", w,
                 h, err);
          return nullptr;
        }
        void* egl = static_cast<void*>(win->egl_surface());
        log::i(kTag,
               "native egl: eglCreateWindowSurface on {} {}x{} Surface -> a "
               "window of its own",
               st != 0 ? "a SurfaceTexture's" : "an ImageReader's", w, h);
        // The session's own display is the compositor's, whose windows give
        // no buffer to hand on; that present shows none of the app's views.
        win->set_hold_buffers(true);
        auto reader = std::make_shared<ReaderWindow>();
        reader->window = std::move(win);
        reader->reader = window;
        reader->texture = st != 0 ? st_id_of(st) : 0;
        std::lock_guard<std::mutex> rlk(g_reader_windows_mu);
        std::erase_if(g_reader_windows, [](const auto& old) {
          return old->window->egl_surface() == nullptr;
        });
        g_reader_windows.push_back(std::move(reader));
        return egl;
      }
      if (g_gl_session.device == nullptr ||
          (g_gl_session.wl_surface == nullptr && !g_gl_session.split)) {
        // No GL session: the app is on the View-tree present, and the window
        // is a SurfaceView's that sits under its other views (see GlPlane).
        if (EGLSurface plane =
                make_gl_plane_surface(static_cast<EGLConfig>(cfg));
            plane != EGL_NO_SURFACE)
          return static_cast<void*>(plane);
        log::w(kTag,
               "native egl: eglCreateWindowSurface with no active GL session");
        return nullptr;
      }
      // Impeller recreates its onscreen surface on each SurfaceHolder callback
      // (surfaceCreated then surfaceChanged), destroying the prior EGLSurface
      // (eglDestroySurface -> Mesa) in between. a4l has a SINGLE toplevel
      // wl_surface, and a wl_surface can back only one wl_egl_window at a time:
      // creating the new window while the old one still wraps the toplevel
      // yields a surface Mesa then rejects (eglMakeCurrent -> EGL_BAD_SURFACE).
      // Tear the old window down FIRST so the new wl_egl_window is the sole
      // occupant of the wl_surface.
      g_gl_session.window.reset();
      std::string err;
      auto win = g_gl_session.split ? make_split_gl_window(cfg, &err)
                                    : g_gl_session.device->make_window(
                                          g_gl_session.w, g_gl_session.h,
                                          g_gl_session.wl_surface, {}, &err,
                                          static_cast<EGLConfig>(cfg));
      if (!win) {
        log::w(kTag, "native egl: make_window failed: {}", err);
        return nullptr;
      }
      void* egl = static_cast<void*>(win->egl_surface());
      g_gl_session.window = std::move(win);  // keep the wl_egl_window alive
      log::i(kTag, "native egl: eglCreateWindowSurface -> GL window on {}",
             g_gl_session.split ? "a gbm surface, presented by the broker"
                                : "acl's toplevel wl_surface");
      return egl;
    };
    nhooks.no_window = [](void*) -> bool {
      std::lock_guard<std::mutex> lk(g_gl_session.mtx);
      return g_gl_session.no_window;
    };
    nhooks.one_window_size = [](void* win, int* w, int* h) {
      // A texture's buffers have the size the app gave it.
      if (const jlong st = st_handle_of_window(win); st != 0) {
        const auto size = st_default_size();
        if (size != nullptr && size(st, w, h) && *w > 0 && *h > 0)
          return 1;
      }
      return remote_surface_size(win, w, h) ||
                     image_reader_window_size(win, w, h)
                 ? 1
                 : 0;
    };
    nhooks.window_size =
        [](void*, int* w,
           int* h) {  // captureless + lock-free: safe under bionic %fs
          // With no GL session the window is a SurfaceView's under the view
          // tree, and its size the view's.
          const bool session = g_gl_session.w > 0 && g_gl_session.h > 0;
          if (w)
            *w = session ? g_gl_session.w
                         : g_gl_plane.w.load(std::memory_order_relaxed);
          if (h)
            *h = session ? g_gl_session.h
                         : g_gl_plane.h.load(std::memory_order_relaxed);
        };
    // Native EGL swap of a SurfaceTexture producer (Telegram's IntroActivity
    // renders + swaps in native code via the bionic libEGL forwarders, not Java
    // EGL10): read the frame back + feed the consumer, same as the Java path.
    // Returns true if handled (the bridge shim then skips Mesa's raw swap — the
    // GlWindow already swapped with the gbm lock/release Mesa's raw swap would
    // omit).
    nhooks.swap_surface = [](void* egl_surface, void*) -> bool {
      return split_gl_swap(egl_surface) ||
             gl_plane_swap(egl_surface, /*on_donor=*/true) ||
             remote_surface_swap(egl_surface, nullptr) ||
             reader_window_swap(egl_surface) ||
             st_readback_and_swap(egl_surface);
    };
    // A --split child renders on Mesa's gbm platform, which has window
    // configs only, and so does an engine in an app that is on the View-tree
    // present (see get_display). An engine's offscreen (pbuffer) surface is
    // backed by a gbm window of its size that is never presented.
    nhooks.offscreen_on_window = [](void*) -> bool {
      if (g_gl_session.split)  // set once, before the engine can ask
        return true;
      std::lock_guard<std::mutex> lk(g_gl_session.mtx);
      return g_gl_session.device == nullptr && g_gl_session.no_gl_session;
    };
    nhooks.surface_destroyed = [](void* egl_surface, void*) {
      gl_session_surface_destroyed(egl_surface);
      reader_window_destroyed(egl_surface);
      gl_plane_surface_destroyed(egl_surface);
      remote_surface_egl_destroyed(egl_surface);
      st_surface_destroyed(egl_surface);
    };
    nhooks.order_configs = [](void*, void* dpy, void** configs, int count) {
      return gfx::order_window_configs(dpy, configs, count);
    };
    nhooks.create_offscreen_surface = [](void*, void* cfg, int w,
                                         int h) -> void* {
      std::lock_guard<std::mutex> lk(g_gl_session.mtx);
      gfx::GlDevice* dev = g_gl_session.device.get();
      if (dev == nullptr && g_gl_session.no_gl_session)
        dev = acl_fallback_gbm_device();
      if (dev == nullptr || w <= 0 || h <= 0 || w > 16384 || h > 16384)
        return nullptr;
      std::string err;
      auto win = dev->make_window(w, h, nullptr, {}, &err,
                                  static_cast<EGLConfig>(cfg));
      if (!win) {
        log::w(kTag, "native egl: offscreen {}x{} surface failed: {}", w, h,
               err);
        return nullptr;
      }
      void* egl = static_cast<void*>(win->egl_surface());
      // Kept for the life of the process: the engine destroys the EGLSurface
      // through Mesa, and an engine has one or two of these.
      static std::vector<std::unique_ptr<gfx::GlWindow>> keep;
      keep.push_back(std::move(win));
      log::i(kTag,
             "native egl: eglCreatePbufferSurface {}x{} -> offscreen window "
             "(the display has no pbuffers)",
             w, h);
      return egl;
    };
    // Flutter external textures: the engine imports an app/producer
    // AHardwareBuffer as an EGLImage via
    // eglCreateImageKHR(EGL_NATIVE_BUFFER_ANDROID, ahb), which host Mesa can't
    // consume. Point the forwarder's translation hook at
    // gfx::egl_image_from_client_buffer (dma-buf import). The typed signature
    // is ABI-compatible with the void*-typed hook slot (all params are
    // pointers).
    nhooks.egl_image_from_client_buffer =
        reinterpret_cast<void* (*)(void*, const void*, const int*, void*)>(
            &acl::gfx::egl_image_from_client_buffer);
    acl::ndk::set_native_gl_hooks(nhooks);
    // Back libandroid's AHardwareBuffer_{describe,acquire,release} with
    // gfx::ahb_*. The typed signatures are ABI-compatible with the void*-typed
    // op slots (AHardwareBuffer*/Desc* are pointers).
    acl::ndk::set_ahb_ops(
        reinterpret_cast<void (*)(const void*, void*)>(&acl::gfx::ahb_describe),
        reinterpret_cast<void (*)(void*)>(&acl::gfx::ahb_acquire),
        reinterpret_cast<void (*)(void*)>(&acl::gfx::ahb_release));
    // And as the dma-buf each is, for an import into Vulkan.
    acl::ndk::set_ahb_dmabuf_op(
        +[](const void* p, acl::ndk::AhbDmabuf* out) -> bool {
          const auto* ahb = static_cast<const ::AHardwareBuffer*>(p);
          if (ahb == nullptr || !ahb->buffer || out == nullptr)
            return false;
          const acl::gfx::DmabufFrame& f = ahb->buffer->frame();
          *out = acl::ndk::AhbDmabuf{
              f.fd,       f.buffer_width(), f.buffer_height(), f.drm_format,
              f.modifier, f.plane_count,    f.stride(),        f.offset()};
          return f.fd >= 0;
        });
#endif
  }

  // App path (GPU): host a REAL android.view.View and present it GPU-native.
  // The app provides ONLY a View subclass (ACL_ART_VIEW_HOST) — like a real
  // app's custom View. a4l's runtime bootstrap (org.acl.internal.HostBootstrap)
  // supplies the framework environment (main Looper, no-Binder ServiceManager,
  // minimal Context); a4l constructs the View, measures/lays it out, and drives
  // it through the Ganesh Vulkan present loop (begin_frame → View.draw on the
  // GPU Canvas → end_frame → tiled dma-buf → Wayland). No software path.
  void graphics_view_demo([[maybe_unused]] JNIEnv* env) {
#if ACL_HAVE_VULKAN && ACL_HAVE_WCS
    const char* host = std::getenv("ACL_ART_VIEW_HOST");
    if (host == nullptr || *host == '\0')
      return;
    constexpr int W = 480, H = 320;

    // Runtime bootstrap: main Looper + no-Binder ServiceManager + a Context
    // factory.
    jclass boot = env->FindClass("org/acl/internal/HostBootstrap");
    if (boot == nullptr) {
      env->ExceptionClear();
      log::w(kTag,
             "view host: HostBootstrap not on classpath "
             "(ACL_ART_HOST_BOOTSTRAP?)");
      return;
    }
    env->CallStaticVoidMethod(boot,
                              env->GetStaticMethodID(boot, "init", "()V"));
    jobject ctx = env->CallStaticObjectMethod(
        boot, env->GetStaticMethodID(boot, "newContext",
                                     "()Landroid/content/Context;"));
    if (env->ExceptionCheck() == JNI_TRUE) {
      env->ExceptionDescribe();
      env->ExceptionClear();
    }

    jclass vcls = env->FindClass(to_jni_name(host).c_str());
    if (vcls == nullptr) {
      env->ExceptionClear();
      log::w(kTag, "view host: {} not found", host);
      env->DeleteLocalRef(boot);
      return;
    }

    // Activity probe: real apps enter via an Activity (onCreate →
    // setContentView), not a directly-constructible View. Map the first wall of
    // the Activity/Window frontier.
    if (jclass actC = env->FindClass("android/app/Activity")) {
      const bool is_activity = env->IsAssignableFrom(vcls, actC) == JNI_TRUE;
      env->DeleteLocalRef(actC);
      if (is_activity) {
        log::i(kTag, "view host: {} is an Activity — attach + onCreate", host);
        jobject act =
            env->NewObject(vcls, env->GetMethodID(vcls, "<init>", "()V"));
        // Lightweight attach (HostBootstrap: mActivityInfo + PhoneWindow), then
        // onCreate.
        env->CallStaticVoidMethod(
            boot,
            env->GetStaticMethodID(
                boot, "attachActivity",
                "(Landroid/app/Activity;Landroid/content/Context;)V"),
            act, ctx);
        if (act != nullptr && env->ExceptionCheck() != JNI_TRUE) {
          env->CallVoidMethod(
              act, env->GetMethodID(vcls, "onCreate", "(Landroid/os/Bundle;)V"),
              static_cast<jobject>(nullptr));
        }
        if (env->ExceptionCheck() == JNI_TRUE) {
          env->ExceptionDescribe();
          env->ExceptionClear();
          log::w(kTag,
                 "view host: Activity attach/onCreate hit a wall "
                 "(Window/attach frontier; "
                 "docs/app-path-scope.md)");
          if (act != nullptr)
            env->DeleteLocalRef(act);
          env->DeleteLocalRef(vcls);
          env->DeleteLocalRef(boot);
          return;
        }
        // Content view = the Window's decor view (root of the installed
        // hierarchy).
        jclass actClass = env->GetObjectClass(act);
        jobject window = env->CallObjectMethod(
            act,
            env->GetMethodID(actClass, "getWindow", "()Landroid/view/Window;"));
        jobject decor =
            window != nullptr
                ? env->CallObjectMethod(
                      window,
                      env->GetMethodID(env->GetObjectClass(window),
                                       "getDecorView", "()Landroid/view/View;"))
                : nullptr;
        if (decor == nullptr || env->ExceptionCheck() == JNI_TRUE) {
          if (env->ExceptionCheck())
            env->ExceptionDescribe();
          env->ExceptionClear();
          log::w(kTag, "view host: Activity has no decor view to present");
          env->DeleteLocalRef(act);
          env->DeleteLocalRef(vcls);
          env->DeleteLocalRef(boot);
          return;
        }
        jclass dcls = env->GetObjectClass(decor);
        constexpr jint kExactlyA = 1 << 30;
        env->CallVoidMethod(decor, env->GetMethodID(dcls, "measure", "(II)V"),
                            static_cast<jint>((W & 0x3FFFFFFF) | kExactlyA),
                            static_cast<jint>((H & 0x3FFFFFFF) | kExactlyA));
        env->CallVoidMethod(decor, env->GetMethodID(dcls, "layout", "(IIII)V"),
                            0, 0, W, H);
        if (env->ExceptionCheck() == JNI_TRUE) {
          env->ExceptionDescribe();
          env->ExceptionClear();
        }
        log::i(
            kTag,
            "view host: Activity {} content view ready; presenting GPU-native",
            host);
        present_content_loop_gpu(decor, W, H);
        env->DeleteLocalRef(act);
        env->DeleteLocalRef(vcls);
        env->DeleteLocalRef(boot);
        return;
      }
    } else {
      env->ExceptionClear();
    }

    jmethodID vctor =
        vcls ? env->GetMethodID(vcls, "<init>", "(Landroid/content/Context;)V")
             : nullptr;
    jobject view = vctor ? env->NewObject(vcls, vctor, ctx) : nullptr;
    if (view == nullptr || env->ExceptionCheck() == JNI_TRUE) {
      if (env->ExceptionCheck())
        env->ExceptionDescribe();
      env->ExceptionClear();
      log::w(kTag, "view host: could not construct View {}", host);
      env->DeleteLocalRef(boot);
      return;
    }
    // measure(EXACTLY W, EXACTLY H) + layout(0,0,W,H) — MeasureSpec.EXACTLY ==
    // 1<<30.
    constexpr jint kExactly = 1 << 30;
    jmethodID measure = env->GetMethodID(vcls, "measure", "(II)V");
    jmethodID layout = env->GetMethodID(vcls, "layout", "(IIII)V");
    env->CallVoidMethod(view, measure,
                        static_cast<jint>((W & 0x3FFFFFFF) | kExactly),
                        static_cast<jint>((H & 0x3FFFFFFF) | kExactly));
    env->CallVoidMethod(view, layout, 0, 0, W, H);
    if (env->ExceptionCheck() == JNI_TRUE) {
      env->ExceptionDescribe();
      env->ExceptionClear();
    }

    log::i(kTag, "view host: {} constructed + laid out; presenting GPU-native",
           host);
    present_content_loop_gpu(view, W, H);
    env->DeleteLocalRef(view);
    env->DeleteLocalRef(vcls);
    env->DeleteLocalRef(boot);
#endif
  }

  // Exercise the Canvas transform/clip + geometry natives on a REAL
  // android.graphics.Canvas (Android host Skia) and verify with pixel readback.
  // Gated by ACL_ART_GRAPHICS_OPS. Each new native is called (so a missing
  // registration surfaces as UnsatisfiedLinkError) and a few pixels are
  // asserted (fill circle, stroke, translate+clip).
  void graphics_ops_check([[maybe_unused]] JNIEnv* env) {
    const char* on = std::getenv("ACL_ART_GRAPHICS_OPS");
    if (on == nullptr || *on == '\0')
      return;
    constexpr int W = 64, H = 64;
    const auto jfail = [&](const char* what) {
      if (env->ExceptionCheck())
        env->ExceptionDescribe();
      env->ExceptionClear();
      log::w(kTag, "graphics ops: {} failed", what);
    };
    jclass bitmapC = env->FindClass("android/graphics/Bitmap");
    jclass configC = env->FindClass("android/graphics/Bitmap$Config");
    jclass canvasC = env->FindClass("android/graphics/Canvas");
    jclass paintC = env->FindClass("android/graphics/Paint");
    if (bitmapC == nullptr || configC == nullptr || canvasC == nullptr ||
        paintC == nullptr)
      return jfail("FindClass");
    jobject argb = env->GetStaticObjectField(
        configC, env->GetStaticFieldID(configC, "ARGB_8888",
                                       "Landroid/graphics/Bitmap$Config;"));
    jobject bmp = env->CallStaticObjectMethod(
        bitmapC,
        env->GetStaticMethodID(
            bitmapC, "createBitmap",
            "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;"),
        W, H, argb);
    if (bmp == nullptr)
      return jfail("createBitmap");
    jobject canvas = env->NewObject(
        canvasC,
        env->GetMethodID(canvasC, "<init>", "(Landroid/graphics/Bitmap;)V"),
        bmp);
    if (canvas == nullptr)
      return jfail("new Canvas");

    const jmethodID drawColor = env->GetMethodID(canvasC, "drawColor", "(I)V");
    const jmethodID drawCircle = env->GetMethodID(
        canvasC, "drawCircle", "(FFFLandroid/graphics/Paint;)V");
    const jmethodID drawRect = env->GetMethodID(
        canvasC, "drawRect", "(FFFFLandroid/graphics/Paint;)V");
    const jmethodID save = env->GetMethodID(canvasC, "save", "()I");
    const jmethodID restore = env->GetMethodID(canvasC, "restore", "()V");
    const jmethodID translate = env->GetMethodID(canvasC, "translate", "(FF)V");
    const jmethodID clipRect = env->GetMethodID(canvasC, "clipRect", "(FFFF)Z");
    const jmethodID setColor = env->GetMethodID(paintC, "setColor", "(I)V");
    const jmethodID setStyle = env->GetMethodID(
        paintC, "setStyle", "(Landroid/graphics/Paint$Style;)V");
    if (drawCircle == nullptr || save == nullptr || translate == nullptr ||
        clipRect == nullptr || setStyle == nullptr)
      return jfail("GetMethodID (ops)");

    // Black background; a red FILL circle at the center; then translate+clip a
    // green rect.
    env->CallVoidMethod(canvas, drawColor, static_cast<jint>(0xFF000000));
    jobject paint =
        env->NewObject(paintC, env->GetMethodID(paintC, "<init>", "()V"));
    jobject fillStyle = env->GetStaticObjectField(
        env->FindClass("android/graphics/Paint$Style"),
        env->GetStaticFieldID(env->FindClass("android/graphics/Paint$Style"),
                              "FILL", "Landroid/graphics/Paint$Style;"));
    env->CallVoidMethod(paint, setStyle, fillStyle);
    env->CallVoidMethod(paint, setColor, static_cast<jint>(0xFFFF0000));  // red
    env->CallVoidMethod(canvas, drawCircle, 32.0f, 32.0f, 16.0f, paint);

    env->CallIntMethod(canvas, save);
    env->CallVoidMethod(canvas, translate, 4.0f, 4.0f);
    env->CallBooleanMethod(canvas, clipRect, 0.0f, 0.0f, 8.0f,
                           8.0f);  // device (4,4)-(12,12)
    env->CallVoidMethod(paint, setColor,
                        static_cast<jint>(0xFF00FF00));  // green
    env->CallVoidMethod(canvas, drawRect, -100.0f, -100.0f, 100.0f, 100.0f,
                        paint);  // clipped
    env->CallVoidMethod(canvas, restore);
    if (env->ExceptionCheck())
      return jfail("draw ops");

    // Text: white "A" in the clear top-right region (y<16 is above the circle)
    // — verifies the SkFont/drawText path (nSetTextSize + nDrawText).
    const jmethodID setTextSize =
        env->GetMethodID(paintC, "setTextSize", "(F)V");
    const jmethodID drawText = env->GetMethodID(
        canvasC, "drawText", "(Ljava/lang/String;FFLandroid/graphics/Paint;)V");
    bool text_ok_call = false;
    if (setTextSize != nullptr && drawText != nullptr) {
      env->CallVoidMethod(paint, setColor,
                          static_cast<jint>(0xFFFFFFFF));  // white
      env->CallVoidMethod(paint, setTextSize, 18.0f);
      jstring s = env->NewStringUTF("A");
      env->CallVoidMethod(canvas, drawText, s, 44.0f, 14.0f,
                          paint);  // baseline (44,14)
      env->DeleteLocalRef(s);
      text_ok_call = env->ExceptionCheck() == JNI_FALSE;
    }
    env->ExceptionClear();

    // drawBitmap: an 8×8 magenta bitmap at (2,40) — clear region left of the
    // circle.
    bool bmp_ok_call = false;
    jobject src = env->CallStaticObjectMethod(
        bitmapC,
        env->GetStaticMethodID(
            bitmapC, "createBitmap",
            "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;"),
        8, 8, argb);
    if (src != nullptr) {
      env->CallVoidMethod(src, env->GetMethodID(bitmapC, "eraseColor", "(I)V"),
                          static_cast<jint>(0xFFFF00FF));  // magenta
      env->CallVoidMethod(
          canvas,
          env->GetMethodID(
              canvasC, "drawBitmap",
              "(Landroid/graphics/Bitmap;FFLandroid/graphics/Paint;)V"),
          src, 2.0f, 40.0f, static_cast<jobject>(nullptr));
      bmp_ok_call = env->ExceptionCheck() == JNI_FALSE;
      env->DeleteLocalRef(src);
    }
    env->ExceptionClear();

    // measureText / getTextBounds on "Ag".
    float advance = 0.0f;
    int bounds_w = 0;
    if (jmethodID measure =
            env->GetMethodID(paintC, "measureText", "(Ljava/lang/String;)F")) {
      jstring t = env->NewStringUTF("Ag");
      advance = env->CallFloatMethod(paint, measure, t);
      jclass rectC = env->FindClass("android/graphics/Rect");
      jobject rb =
          env->NewObject(rectC, env->GetMethodID(rectC, "<init>", "()V"));
      if (jmethodID gtb = env->GetMethodID(
              paintC, "getTextBounds",
              "(Ljava/lang/String;IILandroid/graphics/Rect;)V")) {
        env->CallVoidMethod(paint, gtb, t, 0, 2, rb);
        bounds_w =
            env->CallIntMethod(rb, env->GetMethodID(rectC, "width", "()I"));
      }
      env->DeleteLocalRef(t);
      env->DeleteLocalRef(rb);
      env->DeleteLocalRef(rectC);
    }
    env->ExceptionClear();

    // Path: a filled cyan triangle in the bottom-right (clear of the circle at
    // x<48).
    bool path_ok_call = false;
    if (jclass pathC = env->FindClass("android/graphics/Path")) {
      jobject path =
          env->NewObject(pathC, env->GetMethodID(pathC, "<init>", "()V"));
      const jmethodID moveTo = env->GetMethodID(pathC, "moveTo", "(FF)V");
      const jmethodID lineTo = env->GetMethodID(pathC, "lineTo", "(FF)V");
      const jmethodID close = env->GetMethodID(pathC, "close", "()V");
      const jmethodID drawPath = env->GetMethodID(
          canvasC, "drawPath",
          "(Landroid/graphics/Path;Landroid/graphics/Paint;)V");
      if (path != nullptr && moveTo != nullptr && drawPath != nullptr) {
        env->CallVoidMethod(path, moveTo, 50.0f, 50.0f);
        env->CallVoidMethod(path, lineTo, 62.0f, 50.0f);
        env->CallVoidMethod(path, lineTo, 56.0f, 62.0f);
        env->CallVoidMethod(path, close);
        env->CallVoidMethod(paint, setColor,
                            static_cast<jint>(0xFF00FFFF));  // cyan
        env->CallVoidMethod(canvas, drawPath, path, paint);
        path_ok_call = env->ExceptionCheck() == JNI_FALSE;
      }
      if (path != nullptr)
        env->DeleteLocalRef(path);
      env->DeleteLocalRef(pathC);
    }
    env->ExceptionClear();

    // Matrix: concat a 2×-scale + translate (via setValues) and draw a rect
    // through it — rect(0,0,3,3) → device (2,52)-(8,58), a clear region below
    // the bitmap and circle.
    bool matrix_ok_call = false;
    if (jclass matrixC = env->FindClass("android/graphics/Matrix")) {
      jobject m =
          env->NewObject(matrixC, env->GetMethodID(matrixC, "<init>", "()V"));
      const jmethodID setValues =
          env->GetMethodID(matrixC, "setValues", "([F)V");
      const jmethodID concat =
          env->GetMethodID(canvasC, "concat", "(Landroid/graphics/Matrix;)V");
      if (m != nullptr && setValues != nullptr && concat != nullptr) {
        const jfloat vals[9] = {2,  0, 2, 0, 2,
                                52, 0, 0, 1};  // scale 2, translate (2,52)
        jfloatArray arr = env->NewFloatArray(9);
        env->SetFloatArrayRegion(arr, 0, 9, vals);
        env->CallVoidMethod(m, setValues, arr);
        env->CallIntMethod(canvas, save);
        env->CallVoidMethod(canvas, concat, m);
        env->CallVoidMethod(paint, setColor,
                            static_cast<jint>(0xFFFFFF00));  // yellow
        env->CallVoidMethod(canvas, drawRect, 0.0f, 0.0f, 3.0f, 3.0f, paint);
        env->CallVoidMethod(canvas, restore);
        matrix_ok_call = env->ExceptionCheck() == JNI_FALSE;
        env->DeleteLocalRef(arr);
      }
      if (m != nullptr)
        env->DeleteLocalRef(m);
      env->DeleteLocalRef(matrixC);
    }
    env->ExceptionClear();

    // Gradient: a horizontal red→blue LinearGradient filling a rect in the left
    // strip (x0..14, y16..40) — clear of the circle (x≥16) and bitmap (y≥40).
    bool grad_ok_call = false;
    if (jclass lgC = env->FindClass("android/graphics/LinearGradient")) {
      jclass tmC = env->FindClass("android/graphics/Shader$TileMode");
      jobject clamp = env->GetStaticObjectField(
          tmC, env->GetStaticFieldID(tmC, "CLAMP",
                                     "Landroid/graphics/Shader$TileMode;"));
      jmethodID lgCtor = env->GetMethodID(
          lgC, "<init>", "(FFFFIILandroid/graphics/Shader$TileMode;)V");
      jmethodID setShader = env->GetMethodID(
          paintC, "setShader",
          "(Landroid/graphics/Shader;)Landroid/graphics/Shader;");
      if (lgCtor != nullptr && setShader != nullptr) {
        jobject grad = env->NewObject(lgC, lgCtor, 0.0f, 28.0f, 14.0f, 28.0f,
                                      static_cast<jint>(0xFFFF0000),
                                      static_cast<jint>(0xFF0000FF), clamp);
        if (grad != nullptr) {
          env->CallObjectMethod(paint, setShader, grad);
          env->CallVoidMethod(canvas, drawRect, 0.0f, 16.0f, 14.0f, 40.0f,
                              paint);
          env->CallObjectMethod(paint, setShader,
                                static_cast<jobject>(nullptr));  // clear
          grad_ok_call = env->ExceptionCheck() == JNI_FALSE;
          env->DeleteLocalRef(grad);
        }
      }
      env->DeleteLocalRef(tmC);
      env->DeleteLocalRef(lgC);
    }
    env->ExceptionClear();

    auto read = reinterpret_cast<bool (*)(long, std::uint32_t*, int, int)>(
        ::dlsym(RTLD_DEFAULT, "acl_read_bitmap"));
    if (read == nullptr) {
      log::w(kTag, "graphics ops: acl_read_bitmap missing");
      return;
    }
    std::vector<std::uint32_t> px(static_cast<std::size_t>(W) * H);
    const jlong handle = env->CallLongMethod(
        bmp, env->GetMethodID(bitmapC, "getNativeInstance", "()J"));
    if (!read(handle, px.data(), W, H)) {
      log::w(kTag, "graphics ops: readback failed");
      return;
    }
    const auto at = [&](int x, int y) {
      return px[static_cast<std::size_t>(y) * W + x];
    };
    const bool center_red = at(32, 32) == 0xFFFF0000u;
    const bool bg_black = at(2, 2) == 0xFF000000u;  // outside circle + clip
    const bool clip_green =
        at(6, 6) == 0xFF00FF00u;  // inside translated clip (4,4)-(12,12)
    const bool clip_edge =
        at(2, 2) != 0xFF00FF00u;  // outside the clip stayed black
    // Count non-black pixels in the glyph region (x 40..64, y 0..14) — above
    // the circle (top y=16) and right of the clip (x<12), so any non-black = a
    // rasterized glyph.
    int text_px = 0;
    for (int y = 0; y < 15; ++y)
      for (int x = 40; x < W; ++x)
        if (at(x, y) != 0xFF000000u)
          ++text_px;
    const bool text_ok = text_ok_call && text_px > 0;
    const bool bmp_ok =
        bmp_ok_call && at(4, 42) == 0xFFFF00FFu;  // magenta bitmap at (2,40)
    const bool measure_ok = advance > 0.0f && bounds_w > 0;
    const bool path_ok =
        path_ok_call && at(55, 53) == 0xFF00FFFFu;  // cyan inside the triangle
    const bool matrix_ok =
        matrix_ok_call && at(5, 55) == 0xFFFFFF00u;  // yellow in scaled rect
    // Gradient: left end reddish (R>B), right end bluish (B>R).
    const auto R = [](std::uint32_t p) { return (p >> 16) & 0xffu; };
    const auto B = [](std::uint32_t p) { return p & 0xffu; };
    const bool grad_ok = grad_ok_call && R(at(1, 28)) > B(at(1, 28)) &&
                         B(at(12, 28)) > R(at(12, 28));
    log::i(kTag,
           "graphics ops: circle={} clip={} text={} ({}px) bitmap={} "
           "measure={} path={} "
           "matrix={} gradient={} (l=0x{:08x} r=0x{:08x})",
           center_red, clip_green, text_ok, text_px, bmp_ok, measure_ok,
           path_ok, matrix_ok, grad_ok, at(1, 28), at(12, 28));
    log::i(kTag,
           "graphics ops: geometry + text + bitmap + measure + path + matrix + "
           "gradient {} "
           "(real Canvas, Android Skia)",
           (center_red && bg_black && clip_green && clip_edge && text_ok &&
            bmp_ok && measure_ok && path_ok && matrix_ok && grad_ok)
               ? "PASS"
               : "MISMATCH");
    env->DeleteLocalRef(canvas);
    env->DeleteLocalRef(bmp);
  }

  // S3b (P2.4): the full loop, as a live demo. Gated by ACL_ART_GRAPHICS_DEMO.
  // Drives a real android.graphics render via JNI (Bitmap/Canvas/Paint on
  // Android's Skia), reads the Bitmap's pixels (libacl_graphics_jni
  // acl_read_bitmap) into a gfx::Surface, imports them into a dma-buf (gfx
  // VkRenderTarget), and presents to the Wayland compositor
  // (zwp_linux_dmabuf_v1). Closes app→android.graphics→Android
  // Skia→dma-buf→Wayland.
  void graphics_present_demo([[maybe_unused]] JNIEnv* env) {
#if ACL_HAVE_VULKAN && ACL_HAVE_WCS
    const char* on = std::getenv("ACL_ART_GRAPHICS_DEMO");
    if (on == nullptr || *on == '\0')
      return;
    constexpr int W = 480, H = 320;
    constexpr jint kBg = 0xFF204060, kFg = 0xFFCC8844;

    struct AclDmabuf {
      int fd;
      std::uint32_t width, height, plane_count;
      std::uint32_t offsets[4], strides[4];
      std::uint64_t modifier;
      std::uint32_t drm_format;
    };
    // Present a once-rendered dma-buf frame N times (static demo scene).
    const auto present_frame = [&](const AclDmabuf& f,
                                   const char* title) -> bool {
      wm::DmabufRenderFn present = [&](const std::vector<std::uint64_t>&,
                                       gfx::DmabufFrame* out) -> bool {
        gfx::DmabufFrame fr{};
        fr.fd = f.fd;
        fr.width = f.width;
        fr.height = f.height;
        fr.plane_count = f.plane_count;
        for (std::uint32_t i = 0; i < f.plane_count && i < 4; ++i) {
          fr.planes[i].offset = f.offsets[i];
          fr.planes[i].stride = f.strides[i];
        }
        fr.modifier = f.modifier;
        fr.drm_format = f.drm_format;
        fr.modifier_tiled = f.modifier != 0;
        *out = fr;
        return true;
      };
      return wm::present_dmabuf(present, title, "com.acl.graphics", 3);
    };

    // S4b step 2: ANIMATED GPU loop — a real android.graphics.Canvas re-draws a
    // moving rect each vsync tick onto the Ganesh Vulkan surface, presented via
    // the per-frame dma-buf loop (begin_frame → drawColor/drawRect → end_frame
    // → present). Proves the continuous GPU present path (present_dmabuf_loop)
    // end-to-end. Gated by ACL_ART_GRAPHICS_GPU_LOOP; frame count from the
    // value (default 60).
    if (const char* gl = std::getenv("ACL_ART_GRAPHICS_GPU_LOOP");
        gl != nullptr && *gl != '\0') {
      const std::uint64_t frames = std::strtoull(gl, nullptr, 10) > 1
                                       ? std::strtoull(gl, nullptr, 10)
                                       : 60;
      auto begin = reinterpret_cast<long (*)(int, int)>(
          ::dlsym(RTLD_DEFAULT, "acl_graphics_gpu_begin_frame"));
      auto finish = reinterpret_cast<bool (*)(int, AclDmabuf*)>(
          ::dlsym(RTLD_DEFAULT, "acl_graphics_gpu_end_frame"));
      if (begin == nullptr || finish == nullptr) {
        log::w(kTag, "graphics demo(gpu-loop): begin/end frame missing");
        return;
      }
      const jlong ch = begin(W, H);
      if (ch == 0) {
        log::w(kTag, "graphics demo(gpu-loop): begin_frame failed");
        return;
      }
      jclass canvasC = env->FindClass("android/graphics/Canvas");
      jclass paintC = env->FindClass("android/graphics/Paint");
      if (canvasC == nullptr || paintC == nullptr) {
        env->ExceptionClear();
        return;
      }
      jobject canvas = env->NewObject(
          canvasC, env->GetMethodID(canvasC, "<init>", "(J)V"), ch);
      jobject paint =
          env->NewObject(paintC, env->GetMethodID(paintC, "<init>", "()V"));
      if (canvas == nullptr || paint == nullptr) {
        env->ExceptionClear();
        return;
      }
      const jmethodID drawColor =
          env->GetMethodID(canvasC, "drawColor", "(I)V");
      const jmethodID setColor = env->GetMethodID(paintC, "setColor", "(I)V");
      const jmethodID drawRect = env->GetMethodID(
          canvasC, "drawRect", "(FFFFLandroid/graphics/Paint;)V");
      env->CallVoidMethod(paint, setColor, kFg);
      const wm::DmabufFrameFn render =
          [&](int bufidx, const std::vector<std::uint64_t>&, std::uint64_t,
              std::uint64_t idx, gfx::DmabufFrame* out) -> bool {
        if (idx > 0 && begin(W, H) == 0)
          return false;  // re-arm + clear
        // A rect sweeping horizontally so successive frames visibly differ.
        const float x = 20.0f + static_cast<float>((idx * 8) % 360);
        env->CallVoidMethod(canvas, drawColor, kBg);
        env->CallVoidMethod(canvas, drawRect, x, 60.0f, x + 100.0f, 260.0f,
                            paint);
        if (env->ExceptionCheck() == JNI_TRUE) {
          env->ExceptionClear();
          return false;
        }
        AclDmabuf f{};
        if (!finish(bufidx, &f) || f.fd < 0)
          return false;
        gfx::DmabufFrame fr{};
        fr.fd = f.fd;
        fr.width = f.width;
        fr.height = f.height;
        fr.plane_count = f.plane_count;
        for (std::uint32_t i = 0; i < f.plane_count && i < 4; ++i) {
          fr.planes[i].offset = f.offsets[i];
          fr.planes[i].stride = f.strides[i];
        }
        fr.modifier = f.modifier;
        fr.drm_format = f.drm_format;
        fr.modifier_tiled = f.modifier != 0;
        *out = fr;
        return true;
      };
      const wm::InputCallback no_input;
      const bool ok = wm::present_dmabuf_loop(W, H, "acl graphics (GPU loop)",
                                              "com.acl.graphics", render,
                                              no_input, false, frames);
      log::i(
          kTag,
          "graphics demo(gpu-loop): {} animated frame(s), real Canvas → Ganesh "
          "Vulkan → dma-buf → Wayland {} (zero-copy)",
          frames, ok ? "presented" : "not presented");
      return;
    }

    // S4b: drive the app's REAL android.graphics.Canvas onto the GPU surface
    // (not a hardcoded C++ scene). Real Canvas ops → Android Skia Ganesh Vulkan
    // → tiled dma-buf → Wayland, zero-copy. Gated by
    // ACL_ART_GRAPHICS_GPU_CANVAS.
    if (const char* gc = std::getenv("ACL_ART_GRAPHICS_GPU_CANVAS");
        gc != nullptr && *gc != '\0') {
      auto begin = reinterpret_cast<long (*)(int, int)>(
          ::dlsym(RTLD_DEFAULT, "acl_graphics_gpu_begin_frame"));
      auto finish = reinterpret_cast<bool (*)(int, AclDmabuf*)>(
          ::dlsym(RTLD_DEFAULT, "acl_graphics_gpu_end_frame"));
      if (begin == nullptr || finish == nullptr) {
        log::w(kTag, "graphics demo(gpu-canvas): begin/end frame missing");
        return;
      }
      const auto jfail2 = [&](const char* what) {
        if (env->ExceptionCheck())
          env->ExceptionDescribe();
        env->ExceptionClear();
        log::w(kTag, "graphics demo(gpu-canvas): {} failed", what);
      };
      const jlong ch = begin(W, H);
      if (ch == 0) {
        log::w(kTag, "graphics demo(gpu-canvas): begin_frame failed");
        return;
      }
      jclass canvasC = env->FindClass("android/graphics/Canvas");
      jclass paintC = env->FindClass("android/graphics/Paint");
      if (canvasC == nullptr || paintC == nullptr)
        return jfail2("FindClass");
      jobject canvas = env->NewObject(
          canvasC, env->GetMethodID(canvasC, "<init>", "(J)V"), ch);
      if (canvas == nullptr)
        return jfail2("new Canvas(long)");
      env->CallVoidMethod(canvas,
                          env->GetMethodID(canvasC, "drawColor", "(I)V"), kBg);
      jobject paint =
          env->NewObject(paintC, env->GetMethodID(paintC, "<init>", "()V"));
      env->CallVoidMethod(paint, env->GetMethodID(paintC, "setColor", "(I)V"),
                          kFg);
      env->CallVoidMethod(canvas,
                          env->GetMethodID(canvasC, "drawRect",
                                           "(FFFFLandroid/graphics/Paint;)V"),
                          80.0f, 60.0f, 400.0f, 260.0f, paint);
      if (env->ExceptionCheck())
        return jfail2("draw");
      AclDmabuf f{};
      if (!finish(0, &f) || f.fd < 0) {
        log::w(kTag, "graphics demo(gpu-canvas): end_frame failed");
        return;
      }
      log::i(kTag,
             "graphics demo(gpu-canvas): real android.graphics.Canvas → Ganesh "
             "Vulkan "
             "→ dma-buf (modifier=0x{:x}, {} plane(s))",
             f.modifier, f.plane_count);
      const bool ok = present_frame(f, "acl graphics (GPU Canvas)");
      log::i(
          kTag,
          "graphics demo(gpu-canvas): real Canvas → Ganesh Vulkan → dma-buf → "
          "Wayland {} (zero-copy)",
          ok ? "presented" : "not presented");
      return;
    }

    // S4a: GPU-native zero-copy path. libacl_graphics_jni renders the scene
    // with Android's Skia Ganesh Vulkan STRAIGHT into a modifier-tiled dma-buf
    // VkImage (no CPU upload); a4l presents the exported fd. Gated by
    // ACL_ART_GRAPHICS_GPU.
    if (const char* gpu = std::getenv("ACL_ART_GRAPHICS_GPU");
        gpu != nullptr && *gpu != '\0') {
      auto render =
          reinterpret_cast<bool (*)(int, int, std::uint32_t, int, int, int, int,
                                    std::uint32_t, AclDmabuf*)>(
              ::dlsym(RTLD_DEFAULT, "acl_graphics_gpu_render"));
      if (render == nullptr) {
        log::w(kTag, "graphics demo(gpu): acl_graphics_gpu_render missing");
        return;
      }
      AclDmabuf f{};
      if (!render(W, H, static_cast<std::uint32_t>(kBg), 80, 60, 400, 260,
                  static_cast<std::uint32_t>(kFg), &f) ||
          f.fd < 0) {
        log::w(kTag, "graphics demo(gpu): GPU render failed");
        return;
      }
      log::i(kTag,
             "graphics demo(gpu): Android Skia Ganesh Vulkan rendered into "
             "dma-buf "
             "(modifier=0x{:x}, {} plane(s))",
             f.modifier, f.plane_count);
      const bool ok = present_frame(f, "acl graphics (GPU)");
      log::i(kTag,
             "graphics demo(gpu): android.graphics Skia → Ganesh Vulkan → "
             "dma-buf → "
             "Wayland {} (zero-copy)",
             ok ? "presented" : "not presented");
      return;
    }

    const auto jfail = [&](const char* what) {
      if (env->ExceptionCheck())
        env->ExceptionDescribe();
      env->ExceptionClear();
      log::w(kTag, "graphics demo: {} failed", what);
    };

    // ── Drive a real android.graphics render ────────────────────────────────
    jclass bitmapC = env->FindClass("android/graphics/Bitmap");
    jclass configC = env->FindClass("android/graphics/Bitmap$Config");
    jclass canvasC = env->FindClass("android/graphics/Canvas");
    jclass paintC = env->FindClass("android/graphics/Paint");
    if (bitmapC == nullptr || configC == nullptr || canvasC == nullptr ||
        paintC == nullptr)
      return jfail("FindClass");
    jfieldID argbF = env->GetStaticFieldID(configC, "ARGB_8888",
                                           "Landroid/graphics/Bitmap$Config;");
    jobject argb = env->GetStaticObjectField(configC, argbF);
    jmethodID createBitmap = env->GetStaticMethodID(
        bitmapC, "createBitmap",
        "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;");
    jobject bitmap =
        env->CallStaticObjectMethod(bitmapC, createBitmap, W, H, argb);
    if (bitmap == nullptr)
      return jfail("createBitmap");
    jobject canvas = env->NewObject(
        canvasC,
        env->GetMethodID(canvasC, "<init>", "(Landroid/graphics/Bitmap;)V"),
        bitmap);
    if (canvas == nullptr)
      return jfail("new Canvas");
    env->CallVoidMethod(canvas, env->GetMethodID(canvasC, "drawColor", "(I)V"),
                        kBg);
    jobject paint =
        env->NewObject(paintC, env->GetMethodID(paintC, "<init>", "()V"));
    env->CallVoidMethod(paint, env->GetMethodID(paintC, "setColor", "(I)V"),
                        kFg);
    env->CallVoidMethod(canvas,
                        env->GetMethodID(canvasC, "drawRect",
                                         "(FFFFLandroid/graphics/Paint;)V"),
                        80.0f, 60.0f, 400.0f, 260.0f, paint);
    if (env->ExceptionCheck())
      return jfail("draw");

    // ── Read the rendered pixels → gfx::Surface ─────────────────────────────
    const jlong handle = env->CallLongMethod(
        bitmap, env->GetMethodID(bitmapC, "getNativeInstance", "()J"));
    auto read = reinterpret_cast<bool (*)(long, std::uint32_t*, int, int)>(
        ::dlsym(RTLD_DEFAULT, "acl_read_bitmap"));
    if (read == nullptr) {
      log::w(kTag, "graphics demo: acl_read_bitmap missing");
      return;
    }
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(W) * H);
    if (!read(handle, pixels.data(), W, H)) {
      log::w(kTag, "graphics demo: acl_read_bitmap failed");
      return;
    }
    gfx::Surface surf(W, H);
    surf.blit(pixels.data());

    // ── Import to dma-buf + present to the compositor ───────────────────────
    std::string err;
    auto rt = gfx::VkRenderTarget::Create(W, H, &err);
    if (!rt) {
      log::w(kTag, "graphics demo: no Vulkan render target: {}", err);
      return;
    }
    wm::DmabufRenderFn render = [&](const std::vector<std::uint64_t>&,
                                    gfx::DmabufFrame* out) {
      return rt->import_pixels_to_dmabuf(surf, out, &err);
    };
    const bool ok =
        wm::present_dmabuf(render, "acl graphics", "com.acl.graphics", 3);
    log::i(
        kTag,
        "graphics demo: app→android.graphics→Android Skia→dma-buf→Wayland {}",
        ok ? "presented" : "did not present (no compositor?)");
#endif
  }

  // Pre-load the framework's system assets (framework-res.apk = the android:R.*
  // resources) so Resources.getSystem() resolves real framework resources.
  // AssetManager hardcodes
  // FRAMEWORK_APK_PATH=/system/framework/framework-res.apk with no override,
  // but its createSystemAssetsInZygoteLocked(reinit, path) is public and sets
  // sSystem — so a4l pre-populates from a real path (ACL_ART_FRAMEWORK_RES)
  // before getSystem() runs.
  void load_system_resources(JNIEnv* env) {
    const char* res = std::getenv("ACL_ART_FRAMEWORK_RES");
    if (res == nullptr || *res == '\0')
      return;
    jclass am = env->FindClass("android/content/res/AssetManager");
    if (am == nullptr) {
      env->ExceptionClear();
      return;
    }
    jmethodID create = env->GetStaticMethodID(
        am, "createSystemAssetsInZygoteLocked", "(ZLjava/lang/String;)V");
    if (create == nullptr) {
      env->ExceptionClear();
      return;
    }
    jstring path = env->NewStringUTF(res);
    env->CallStaticVoidMethod(am, create, JNI_FALSE, path);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      log::w(kTag, "ART framework resources: failed to load {}", res);
    } else {
      log::i(kTag, "ART framework resources: loaded {}", res);
    }
    env->DeleteLocalRef(path);
    env->DeleteLocalRef(am);
  }

  // Populate a minimal build.prop before the app's framework classes
  // initialize. Many framework static initializers read system properties and
  // crash on empty values (e.g. android.os.Build.<clinit> indexes
  // ro.product.cpu.abilist* — a length-0 array without these). On host,
  // properties are an in-process map that SystemProperties.set writes, so a4l
  // seeds the essential set. Done after the SystemProperties native is
  // registered above; the build identity is a4l's own, not a certified
  // device's. An app's native code is given the same table
  // (ndk/bionic/acl_system_props.h).
  void populate_system_properties(JNIEnv* env) {
    jclass sp = env->FindClass("android/os/SystemProperties");
    if (sp == nullptr) {
      env->ExceptionClear();
      return;
    }
    jmethodID set = env->GetStaticMethodID(
        sp, "set", "(Ljava/lang/String;Ljava/lang/String;)V");
    if (set == nullptr) {
      env->ExceptionClear();
      return;
    }
    int n = 0;
    for (const acl_system_prop& p : kAclSystemProps) {
      jstring k = env->NewStringUTF(p.key);
      jstring v = env->NewStringUTF(p.value);
      env->CallStaticVoidMethod(sp, set, k, v);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
      } else {
        ++n;
      }
      env->DeleteLocalRef(k);
      env->DeleteLocalRef(v);
    }
    env->DeleteLocalRef(sp);
    log::i(kTag, "ART build.prop: seeded {} system propert{}", n,
           n == 1 ? "y" : "ies");
  }
};

}  // namespace

std::unique_ptr<Vm> make_jvm_vm(VmConfig config) {
  return std::make_unique<JvmVm>(std::move(config));
}

std::unique_ptr<Vm> make_art_vm(VmConfig config) {
  return std::make_unique<ArtVm>(std::move(config));
}

}  // namespace acl::runtime
