// SPDX-License-Identifier: Apache-2.0
// Provenance: android.media.ImageReader native contract (AOSP
// frameworks/base/media/java/android/ media/ImageReader.java — method
// names/descriptors, mNativeContext/mNativeBuffer/mTimestamp fields,
// postEventFromNative, ACQUIRE_* codes, the private HardwareBuffer(long)
// from-native constructor). Implementation is acl-original over
// gfx::BufferQueue. No GPL-3.0 sources.

#include "runtime/image_reader_jni.h"

#include "acl_config.h"

#if ACL_HAVE_GL

#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_set>

#include "gfx/ahardware_buffer.h"
#include "gfx/buffer_queue.h"
#include "log/log.h"
#include "ndk/bionic_runtime.h"
#include "runtime/cpu_window.h"
#include "runtime/remote_surface.h"

namespace acl::runtime {
namespace {
constexpr const char* kTag = "acl.media.imagereader";
// HostBootstrap.GL_PLANE_SURFACE, what the Surface of an engine's view holds.
constexpr std::int64_t kGlPlaneSurface = 1;

// Cached ids (resolved once in register_image_reader_natives; classes are
// boot-classpath, stable).
jclass g_reader_cls = nullptr;  // global ref: android.media.ImageReader
jmethodID g_post_event =
    nullptr;                   // static ImageReader.postEventFromNative(Object)
jfieldID g_ctx_fid = nullptr;  // ImageReader.mNativeContext (J)
jfieldID g_img_buf_fid = nullptr;  // ImageReader$SurfaceImage.mNativeBuffer (J)
jfieldID g_img_ts_fid = nullptr;   // ImageReader$SurfaceImage.mTimestamp (J)
jclass g_hb_cls = nullptr;       // global ref: android.hardware.HardwareBuffer
jmethodID g_hb_ctor = nullptr;   // private HardwareBuffer(long)
jclass g_surface_cls = nullptr;  // global ref: android.view.Surface
jmethodID g_surface_ctor =
    nullptr;  // private Surface(long) — pure-Java, no Surface natives needed
jfieldID g_surface_ctx_fid =
    nullptr;  // android.view.Surface.mNativeObject (J) — our ReaderCtx
JavaVM* g_anw_vm =
    nullptr;  // for the ANativeWindow_fromSurface producer resolve (GetEnv)

// The public ImageFormat values of a reader an app reads the bytes of.
constexpr jint kFormatYuv = 0x23;  // YUV_420_888
constexpr jint kFormatJpeg = 0x100;
constexpr jint kFormatBlob = 0x21;  // HAL_PIXEL_FORMAT_BLOB: a JPEG too

// The images a reader has been given as bytes (image_reader_push), in order.
// Whoever gives them keeps this alive; the reader may be closed meanwhile.
struct ByteImages {
  std::mutex mu;
  std::deque<std::unique_ptr<ImageBytes>> ready;             // guarded by mu
  std::map<ImageBytes*, std::unique_ptr<ImageBytes>> taken;  // guarded by mu
  std::size_t most = 1;                                      // maxImages
  bool closed = false;                                       // guarded by mu
};

struct ReaderCtx {
  // Null for a JPEG reader: its images are bytes only.
  std::unique_ptr<gfx::BufferQueue> queue;
  std::shared_ptr<ByteImages> bytes = std::make_shared<ByteImages>();
  jint format = 0;
  jint width = 0, height = 0;
  jlong usage = 0;
  JavaVM* vm = nullptr;
  jobject weak_self = nullptr;  // global ref to WeakReference<ImageReader>
  bool self_produce = false;    // ACL_IMAGEREADER_TEST_PRODUCER: run a producer
                                // thread of test frames
  int frame = 0;
  std::thread producer;  // self-produce: queues an animated frame every ~30ms
  std::atomic<bool> stop{false};
  ::AHardwareBuffer* anw_pending =
      nullptr;  // dequeued+locked by ANativeWindow_lock, until unlockAndPost
  // The SurfaceTexture this producer was made from (new
  // Surface(SurfaceTexture)): its id in graphics_jni, 0 otherwise.
  jlong surface_texture_id = 0;
  bool of_view = false;  // made for a video SurfaceView
  // An NDK reader (AImageReader): no Java ImageReader. Its listener's thread
  // waits here for frames.
  bool ndk = false;
  std::mutex frame_mu;
  std::condition_variable frame_cv;
  bool frame_arrived = false;
};

// Live ImageReader contexts, so an ANativeWindow producer can validate that a
// Surface's mNativeObject is really one of our readers (and not the GL-window
// token) before cycling its BufferQueue. Small N.
std::mutex g_readers_mu;
std::unordered_set<ReaderCtx*> g_readers;
bool reader_live(ReaderCtx* ctx) {
  std::lock_guard<std::mutex> lk(g_readers_mu);
  return g_readers.count(ctx) != 0;
}

// The images of bytes the app holds, of every reader: SurfaceImage's natives
// are given the image alone.
std::mutex g_bytes_mu;
std::map<const void*, std::weak_ptr<ByteImages>> g_byte_images;

// The image of bytes `image` stands for, or null for one that is a buffer. It
// is the app's until it closes the image.
ImageBytes* bytes_of(jlong native_buffer) {
  std::lock_guard<std::mutex> lk(g_bytes_mu);
  auto* p = reinterpret_cast<ImageBytes*>(native_buffer);
  return g_byte_images.count(p) != 0 ? p : nullptr;
}

// ImageReader.postEventFromNative: an image is there.
void post_image_here(JavaVM* vm, jobject weak_self) {
  if (vm == nullptr || g_reader_cls == nullptr || g_post_event == nullptr)
    return;
  JNIEnv* e = nullptr;
  bool attached = false;
  if (vm->GetEnv(reinterpret_cast<void**>(&e), JNI_VERSION_1_6) != JNI_OK) {
    if (vm->AttachCurrentThread(reinterpret_cast<void**>(&e), nullptr) !=
        JNI_OK)
      return;
    attached = true;
  }
  jvalue a;
  a.l = weak_self;
  // The A-variant: a variadic call is mangled on an engine's thread.
  e->CallStaticVoidMethodA(g_reader_cls, g_post_event, &a);
  if (e->ExceptionCheck())
    e->ExceptionClear();
  if (attached)
    vm->DetachCurrentThread();
}

// The same, from under an app's eglSwapBuffers too.
void post_image(JavaVM* vm, jobject weak_self) {
  std::pair<JavaVM*, jobject> of{vm, weak_self};
  acl_gl_run_off_donor(
      +[](void* p) {
        const auto* a = static_cast<const std::pair<JavaVM*, jobject>*>(p);
        post_image_here(a->first, a->second);
      },
      &of);
}

// ── ANativeWindow producer ops (backing libandroid's ANativeWindow_* via
// set_anw_ops) ───────────── Resolve a producer Surface to its ImageReader:
// read Surface.mNativeObject (its ReaderCtx, set by nativeGetSurface) via JNI
// on the calling thread's env (GetEnv — the proven up-call pattern, same as
// postEventFromNative), and return it only if it's a live reader. NULL for any
// other surface (the GL window), so ANativeWindow_fromSurface falls back to its
// identity token. Runs under glibc %fs (the trampoline swapped), where the
// local `surface` ref is valid because it's the same thread.
void* anw_from_surface(void* jsurface) {
  if (g_anw_vm == nullptr || g_surface_ctx_fid == nullptr ||
      jsurface == nullptr)
    return nullptr;
  JNIEnv* env = nullptr;
  if (g_anw_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) !=
      JNI_OK)
    return nullptr;
  const jlong no =
      env->GetLongField(static_cast<jobject>(jsurface), g_surface_ctx_fid);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return nullptr;
  }
  // One from another process is a window too (eglCreateWindowSurface).
  if (auto* remote = reinterpret_cast<void*>(no); remote_surface_is(remote))
    return remote;
  auto* ctx = reinterpret_cast<ReaderCtx*>(no);
  return reader_live(ctx) ? ctx : nullptr;
}
// Producer dequeues + CPU-maps the next free buffer. -EAGAIN when the pool is
// momentarily full (all buffers outstanding) so the producer retries; -EBUSY if
// a prior lock wasn't posted; -EINVAL on a dead reader / map failure. On 0,
// *out describes the mapped buffer and it stays "pending" until post.
//
// A window with no context is the one libandroid gives for a Surface that is no
// reader's: the view an engine draws in, where the plane is that view's. It and
// a video view's are drawn into through cpu_window.
std::int64_t view_window(void* anw) {
  return anw == nullptr ? kGlPlaneSurface : reinterpret_cast<std::int64_t>(anw);
}
int anw_lock(void* anw, ndk::AnwBuffer* out) {
  auto* ctx = reinterpret_cast<ReaderCtx*>(anw);
  if (out != nullptr) {
    const int rc = cpu_window_lock(view_window(anw), out);
    if (rc != -ENODEV || anw == nullptr)
      return rc;
  }
  if (!reader_live(ctx) || out == nullptr || !ctx->queue)
    return -EINVAL;
  if (ctx->of_view)
    return -ENODEV;  // and the view has no surface any more
  if (ctx->anw_pending != nullptr)
    return -EBUSY;
  ::AHardwareBuffer* b = ctx->queue->dequeue();
  if (b == nullptr)
    return -EAGAIN;
  std::uint32_t stride_bytes = 0;
  void* bits = gfx::ahb_lock(b, &stride_bytes);
  if (bits == nullptr)
    return -EINVAL;  // buffer returns to FREE at next dequeue (still owned by
                     // queue)
  ctx->anw_pending = b;
  ::AHardwareBuffer_Desc d{};
  gfx::ahb_describe(b, &d);
  out->bits = bits;
  out->width = static_cast<std::int32_t>(d.width);
  out->height = static_cast<std::int32_t>(d.height);
  out->stride = static_cast<std::int32_t>(stride_bytes /
                                          4);  // 4 bytes/px (RGBA/ABGR8888)
  out->format = 1;                             // WINDOW_FORMAT_RGBA_8888
  return 0;
}
// Producer publishes the pending buffer: unmap + queue -> onImageAvailable ->
// the engine composites.
int anw_unlock_post(void* anw) {
  auto* ctx = reinterpret_cast<ReaderCtx*>(anw);
  // A reader's own pending buffer was locked before the plane was the view's.
  if (!reader_live(ctx) || ctx->anw_pending == nullptr)
    return cpu_window_post(view_window(anw));
  if (!reader_live(ctx))
    return -EINVAL;
  if (ctx->anw_pending == nullptr)
    return -EINVAL;
  ::AHardwareBuffer* b = ctx->anw_pending;
  ctx->anw_pending = nullptr;
  gfx::ahb_unlock(b);
  ctx->queue->queue(b);
  return 0;
}

// Taken for every window, as Android does; it has an effect where the app draws
// with the CPU. A reader's buffers have the size it was made with.
int anw_geometry(void* anw, int w, int h, int format) {
  const int rc = cpu_window_geometry(view_window(anw), w, h, format);
  return rc == -EINVAL ? rc : 0;
}

// A recognizable animated ARGB color from a frame counter (~3s R/G/B cycle).
std::uint32_t hue(int frame) {
  const double t = (frame % 90) / 90.0 * 6.283185;
  auto ch = [](double x) {
    return static_cast<std::uint32_t>((0.5 + 0.5 * x) * 255.0) & 0xffu;
  };
  return 0xFF000000u | (ch(__builtin_sin(t)) << 16) |
         (ch(__builtin_sin(t + 2.094)) << 8) | ch(__builtin_sin(t + 4.188));
}

ReaderCtx* ctx_of(JNIEnv* env, jobject reader) {
  return g_ctx_fid != nullptr ? reinterpret_cast<ReaderCtx*>(
                                    env->GetLongField(reader, g_ctx_fid))
                              : nullptr;
}
::AHardwareBuffer* img_buf(JNIEnv* env, jobject image) {
  return g_img_buf_fid != nullptr ? reinterpret_cast<::AHardwareBuffer*>(
                                        env->GetLongField(image, g_img_buf_fid))
                                  : nullptr;
}
jlong now_ns() {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<jlong>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

// ── ImageReader natives
// ─────────────────────────────────────────────────────────────────────────
void JNICALL IR_nativeClassInit(JNIEnv*, jclass) {
}  // ids are cached at register time

// Queues the frames an engine swapped (image_reader_window_queue). A thread of
// its own: a queue tells its reader through Java, and the engine's thread is
// on the GL library's thread pointer in a swap. Started with the first reader,
// and there for the life of the process.
struct Poster {
  struct Frame {
    const void* window;
    ::AHardwareBuffer* ahb;
    std::function<void()> on_done;
  };
  std::mutex mu;
  std::condition_variable cv;
  std::deque<Frame> frames;  // no more than the engines' windows have buffers

  Poster() {
    std::thread([this] { run(); }).detach();
  }
  [[noreturn]] void run() {
    for (;;) {
      std::unique_lock<std::mutex> lk(mu);
      cv.wait(lk, [this] { return !frames.empty(); });
      Frame f = std::move(frames.front());
      frames.pop_front();
      lk.unlock();
      // Held over the call, so that the reader is not closed meanwhile. It
      // posts to the listener's Handler and runs no code of the app's.
      std::unique_lock<std::mutex> readers(g_readers_mu);
      auto it = std::find_if(g_readers.begin(), g_readers.end(),
                             [&](ReaderCtx* c) { return c == f.window; });
      if (it != g_readers.end() && (*it)->queue) {
        // What it was made for, as a buffer of the reader's own says: Bitmap
        // asks for USAGE_GPU_SAMPLED_IMAGE.
        f.ahb->desc.usage = static_cast<std::uint64_t>((*it)->usage);
        (*it)->queue->queue_imported(f.ahb, std::move(f.on_done));
        continue;
      }
      readers.unlock();
      gfx::ahb_release(f.ahb);
      f.on_done();
    }
  }
};
Poster& poster() {
  static auto* const p = new Poster();
  return *p;
}

void JNICALL IR_nativeInit(JNIEnv* env,
                           jobject thiz,
                           jobject weakSelf,
                           jint w,
                           jint h,
                           jint maxImgs,
                           jlong usage,
                           jint hbFormat,
                           jint /*dataSpace*/) {
  std::string err;
  const bool jpeg = hbFormat == kFormatJpeg || hbFormat == kFormatBlob;
  std::unique_ptr<gfx::BufferQueue> q;
  if (!jpeg)
    q = gfx::BufferQueue::create(
        static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h),
        static_cast<std::uint32_t>(hbFormat), static_cast<std::uint64_t>(usage),
        maxImgs, &err);
  if (!q && !jpeg) {
    log::w(kTag, "nativeInit {}x{} failed: {}", w, h, err);
    return;
  }
  poster();
  auto* ctx = new ReaderCtx();
  ctx->queue = std::move(q);
  ctx->format = hbFormat;
  ctx->width = w;
  ctx->height = h;
  ctx->usage = usage;
  ctx->bytes->most = static_cast<std::size_t>(std::max<jint>(1, maxImgs));
  env->GetJavaVM(&ctx->vm);
  ctx->weak_self = env->NewGlobalRef(weakSelf);
  ReaderCtx* c = ctx;
  // A produced frame fires onImageAvailable via the static
  // postEventFromNative(weakSelf). Runs on the producer thread — attach it if
  // needed (it may be a bionic engine/codec thread).
  if (ctx->queue)
    ctx->queue->set_on_frame_available(
        [c] { post_image(c->vm, c->weak_self); });
  ctx->self_produce =
      ctx->queue && std::getenv("ACL_IMAGEREADER_TEST_PRODUCER") != nullptr;
  {
    std::lock_guard<std::mutex> lk(g_readers_mu);
    g_readers.insert(ctx);
  }  // ANativeWindow producer registry
  env->SetLongField(thiz, g_ctx_fid, reinterpret_cast<jlong>(ctx));
  log::i(kTag, "nativeInit {}x{} maxImages={} hbFormat={} self_produce={}", w,
         h, maxImgs, hbFormat, ctx->self_produce);

  // Test PRODUCER THREAD: once ImageReaderSurfaceProducer installs its
  // OnImageAvailableListener (just after nativeGetSurface returns), keep
  // dequeuing a free buffer, filling it with the next animated hue, and queuing
  // it (~30fps). Each queue() fires on_frame_available -> postEventFromNative
  // -> the listener's handler -> the engine's acquireLatestImage/composite (on
  // its own threads). Producing off-thread here (only dequeue/fill/queue + a
  // post) decouples us from the consumer's cadence, so the frame genuinely
  // animates. dequeue() returns null while all buffers are outstanding — skip
  // and retry (the consumer's acquire_latest recycles them). Joined in
  // nativeClose.
  if (ctx->self_produce) {
    ctx->producer = std::thread([c] {
      timespec warm{0, 300 * 1000 * 1000};
      nanosleep(&warm, nullptr);  // let the listener install first
      while (!c->stop.load(std::memory_order_acquire)) {
        if (::AHardwareBuffer* p = c->queue->dequeue()) {
          gfx::ahb_fill_color(p, hue(c->frame++));
          c->queue->queue(p);  // -> on_frame_available -> postEventFromNative
                               // -> engine acquires
        }
        timespec tick{0, 30 * 1000 * 1000};
        nanosleep(&tick, nullptr);
      }
    });
  }
}

void JNICALL IR_nativeClose(JNIEnv* env, jobject thiz) {
  ReaderCtx* ctx = ctx_of(env, thiz);
  if (ctx == nullptr)
    return;
  {
    std::lock_guard<std::mutex> lk(g_readers_mu);
    g_readers.erase(ctx);
  }  // no new ANativeWindow producer calls
  ctx->stop.store(true, std::memory_order_release);
  if (ctx->producer.joinable())
    ctx->producer.join();  // stop producing before tearing down the queue
  {
    // An image the app still holds is let go with the reader, as Android's is.
    std::lock_guard<std::mutex> lk(ctx->bytes->mu);
    std::lock_guard<std::mutex> all(g_bytes_mu);
    ctx->bytes->closed = true;
    for (const auto& [image, owned] : ctx->bytes->taken)
      g_byte_images.erase(image);
    ctx->bytes->taken.clear();
    ctx->bytes->ready.clear();
  }
  if (ctx->weak_self != nullptr)
    env->DeleteGlobalRef(ctx->weak_self);
  delete ctx;  // BufferQueue destructor releases the pooled buffers
  env->SetLongField(thiz, g_ctx_fid, 0);
}

// acquireLatestImage's engine step: bind the newest ready buffer to the
// SurfaceImage. 0=SUCCESS, 1=NO_BUFS (ImageReader's ACQUIRE_SUCCESS /
// ACQUIRE_NO_BUFS).
jint JNICALL IR_nativeImageSetup(JNIEnv* env,
                                 jobject thiz,
                                 jobject image_obj,
                                 jboolean /*legacy*/) {
  ReaderCtx* ctx = ctx_of(env, thiz);
  if (ctx == nullptr)
    return 1;
  {
    ByteImages& b = *ctx->bytes;
    std::lock_guard<std::mutex> lk(b.mu);
    if (!b.ready.empty()) {
      if (b.taken.size() >= b.most)
        return 2;  // ACQUIRE_MAX_IMAGES
      std::unique_ptr<ImageBytes> image = std::move(b.ready.front());
      b.ready.pop_front();
      ImageBytes* p = image.get();
      b.taken[p] = std::move(image);
      {
        std::lock_guard<std::mutex> all(g_bytes_mu);
        g_byte_images[p] = ctx->bytes;
      }
      env->SetLongField(image_obj, g_img_buf_fid, reinterpret_cast<jlong>(p));
      env->SetLongField(image_obj, g_img_ts_fid, p->timestamp);
      return 0;
    }
    if (!ctx->queue)
      return 1;
  }
  // Bind the newest ready buffer (the producer thread queues them; see
  // nativeInit). acquire_latest recycles older ready buffers so the drain loop
  // terminates once none are newer. NO_BUFS -> 1.
  ::AHardwareBuffer* b = ctx->queue->acquire_latest();
  if (b == nullptr)
    return 1;
  env->SetLongField(image_obj, g_img_buf_fid, reinterpret_cast<jlong>(b));
  env->SetLongField(image_obj, g_img_ts_fid, now_ns());
  if (ctx->frame <= 3 || ctx->frame % 60 == 0)
    log::i(kTag, "nativeImageSetup ok (frame {})", ctx->frame);
  return 0;
}

void JNICALL IR_nativeReleaseImage(JNIEnv* env, jobject thiz, jobject image) {
  ReaderCtx* ctx = ctx_of(env, thiz);
  if (image != nullptr && ctx != nullptr) {
    if (ImageBytes* p = bytes_of(env->GetLongField(image, g_img_buf_fid))) {
      std::lock_guard<std::mutex> lk(ctx->bytes->mu);
      {
        std::lock_guard<std::mutex> all(g_bytes_mu);
        g_byte_images.erase(p);
      }
      ctx->bytes->taken.erase(p);
      env->SetLongField(image, g_img_buf_fid, 0);
      return;
    }
  }
  ::AHardwareBuffer* b = img_buf(env, image);
  if (std::getenv("ACL_IR_DIAG") != nullptr)
    log::i(kTag, "nativeReleaseImage b={}", (void*)b);
  if (ctx != nullptr && b != nullptr)
    ctx->queue->release(b);
  if (image != nullptr)
    env->SetLongField(image, g_img_buf_fid, 0);
}

jint JNICALL IR_nativeDetachImage(JNIEnv*, jobject, jobject) {
  return 0;
}
void JNICALL IR_nativeDiscardFreeBuffers(JNIEnv*, jobject) {}
// The producer-side Surface (M3c stage 3). Return a real android.view.Surface
// whose mNativeObject is this reader's ReaderCtx — a valid, non-null handle so
// the engine's ImageReaderSurfaceProducer activates. Surface(long) is pure Java
// (no Surface natives). The ANativeWindow producer over the BufferQueue
// (ANativeWindow_fromSurface reads mNativeObject) lands next; the
// consumer/composite path works via the ImageReader directly.
jobject JNICALL IR_nativeGetSurface(JNIEnv* env, jobject thiz) {
  ReaderCtx* ctx = ctx_of(env, thiz);
  if (ctx == nullptr || g_surface_cls == nullptr || g_surface_ctor == nullptr)
    return nullptr;
  jvalue a;
  a.j = reinterpret_cast<jlong>(ctx);
  jobject surf = env->NewObjectA(g_surface_cls, g_surface_ctor, &a);
  if (surf == nullptr) {
    env->ExceptionClear();
    return nullptr;
  }
  log::i(kTag, "nativeGetSurface -> Surface(mNativeObject=ctx)");
  return surf;
}
jobjectArray JNICALL IR_nativeCreateImagePlanes(JNIEnv*,
                                                jclass,
                                                jint,
                                                jobject,
                                                jint,
                                                jint,
                                                jint,
                                                jint,
                                                jint,
                                                jint) {
  return nullptr;  // HardwareBuffer-format readers use getHardwareBuffer(), not
                   // planes
}
void JNICALL IR_nativeUnlockGraphicBuffer(JNIEnv*, jclass, jobject) {}

// ── ImageReader$SurfaceImage natives
// ────────────────────────────────────────────────────────────
jobject JNICALL SI_nativeGetHardwareBuffer(JNIEnv* env, jobject thiz) {
  if (bytes_of(env->GetLongField(thiz, g_img_buf_fid)) != nullptr)
    return nullptr;  // not a buffer
  ::AHardwareBuffer* b = img_buf(env, thiz);
  const bool diag = std::getenv("ACL_IR_DIAG") != nullptr;
  if (diag)
    log::i(kTag, "getHardwareBuffer: enter b={} tid={}", (void*)b,
           static_cast<long>(::syscall(SYS_gettid)));
  if (b == nullptr || g_hb_cls == nullptr || g_hb_ctor == nullptr)
    return nullptr;
  // The returned HardwareBuffer holds its OWN ref (its NativeAllocationRegistry
  // finalizer releases it); the BufferQueue keeps its ref until
  // nativeReleaseImage.
  gfx::ahb_acquire(b);
  // NewObjectA (explicit jvalue array), NOT the variadic NewObject: through
  // a4l's wrapped/%fs- switching JNIEnv on the engine's raster thread, a
  // variadic jlong is mangled (arrives as 2).
  jvalue arg;
  arg.j = reinterpret_cast<jlong>(b);
  jobject hb = env->NewObjectA(g_hb_cls, g_hb_ctor, &arg);
  if (hb == nullptr) {
    env->ExceptionClear();
    gfx::ahb_release(b);
    return nullptr;
  }
  if (diag) {
    jmethodID gw = env->GetMethodID(g_hb_cls, "getWidth", "()I");
    jmethodID gf = env->GetMethodID(g_hb_cls, "getFormat", "()I");
    jint w = gw != nullptr ? env->CallIntMethod(hb, gw) : -1;
    jint fmt = gf != nullptr ? env->CallIntMethod(hb, gf) : -1;
    if (env->ExceptionCheck())
      env->ExceptionClear();
    log::i(kTag,
           "getHardwareBuffer: hb.getWidth()={} getFormat()={} (expect 256, 1)",
           w, fmt);
  }
  return hb;
}
// An image's size is the picture's, as Android's is its buffer's crop: a
// decoder's buffer is the coded picture, which may be larger. A buffer with
// no picture size of its own is all picture.
jint JNICALL SI_nativeGetWidth(JNIEnv* env, jobject thiz) {
  if (const ImageBytes* p = bytes_of(env->GetLongField(thiz, g_img_buf_fid)))
    return static_cast<jint>(p->width);
  ::AHardwareBuffer* b = img_buf(env, thiz);
  if (b == nullptr)
    return 0;
  if (b->buffer && b->buffer->frame().width != 0)
    return static_cast<jint>(b->buffer->frame().width);
  ::AHardwareBuffer_Desc d{};
  gfx::ahb_describe(b, &d);
  return static_cast<jint>(d.width);
}
jint JNICALL SI_nativeGetHeight(JNIEnv* env, jobject thiz) {
  if (const ImageBytes* p = bytes_of(env->GetLongField(thiz, g_img_buf_fid)))
    return static_cast<jint>(p->height);
  ::AHardwareBuffer* b = img_buf(env, thiz);
  if (b == nullptr)
    return 0;
  if (b->buffer && b->buffer->frame().height != 0)
    return static_cast<jint>(b->buffer->frame().height);
  ::AHardwareBuffer_Desc d{};
  gfx::ahb_describe(b, &d);
  return static_cast<jint>(d.height);
}
jint JNICALL SI_nativeGetFormat(JNIEnv* env,
                                jobject thiz,
                                jint /*readerFormat*/) {
  if (const ImageBytes* p = bytes_of(env->GetLongField(thiz, g_img_buf_fid)))
    return p->format;
  ::AHardwareBuffer* b = img_buf(env, thiz);
  if (b == nullptr)
    return 0;
  ::AHardwareBuffer_Desc d{};
  gfx::ahb_describe(b, &d);
  return static_cast<jint>(d.format);
}
jint JNICALL SI_nativeGetFenceFd(JNIEnv*, jobject) {
  return -1;
}  // no fence; buffer is ready
// The planes of an image of bytes: the JPEG in one, or Y, U and V. Null for a
// buffer, whose reader is asked for its HardwareBuffer.
jobjectArray JNICALL
SI_nativeCreatePlanes(JNIEnv* env, jobject thiz, jint count, jint, jlong) {
  ImageBytes* p = bytes_of(env->GetLongField(thiz, g_img_buf_fid));
  if (p == nullptr || count != static_cast<jint>(p->planes.size()))
    return nullptr;
  jclass cls =
      env->FindClass("android/media/ImageReader$SurfaceImage$SurfacePlane");
  jmethodID make =
      cls != nullptr
          ? env->GetMethodID(cls, "<init>",
                             "(Landroid/media/ImageReader$SurfaceImage;"
                             "IILjava/nio/ByteBuffer;)V")
          : nullptr;
  jobjectArray out =
      make != nullptr ? env->NewObjectArray(count, cls, nullptr) : nullptr;
  for (jint i = 0; out != nullptr && i < count; ++i) {
    const ImageBytes::Plane& plane = p->planes[static_cast<std::size_t>(i)];
    jobject buffer = env->NewDirectByteBuffer(p->data.data() + plane.offset,
                                              static_cast<jlong>(plane.size));
    if (buffer == nullptr)
      return nullptr;
    jvalue a[4];
    a[0].l = thiz;
    a[1].i = plane.row_stride;
    a[2].i = plane.pixel_stride;
    a[3].l = buffer;
    jobject o = env->NewObjectA(cls, make, a);
    if (o == nullptr)
      return nullptr;
    env->SetObjectArrayElement(out, i, o);
    env->DeleteLocalRef(o);
    env->DeleteLocalRef(buffer);
  }
  return out;
}

// ── android.media.PublicFormatUtils (also from media_jni)
// ───────────────────────────────────────── public<->HAL format mapping. For
// the direct formats a4l handles (RGBA_8888, PRIVATE/ IMPLEMENTATION_DEFINED)
// the public value already equals the HAL value, so map identically; dataspace
// is advisory (UNKNOWN).
jint JNICALL PFU_nativeGetHalFormat(JNIEnv*, jclass, jint imageFormat) {
  return imageFormat;
}
jint JNICALL PFU_nativeGetHalDataspace(JNIEnv*, jclass, jint) {
  return 0; /* DATASPACE_UNKNOWN */
}
jint JNICALL PFU_nativeGetPublicFormat(JNIEnv*,
                                       jclass,
                                       jint imageFormat,
                                       jint) {
  return imageFormat;
}

bool bind(JNIEnv* env, const char* cls, const JNINativeMethod* m, int n) {
  jclass c = env->FindClass(cls);
  if (c == nullptr) {
    env->ExceptionClear();
    return false;
  }
  const bool ok = env->RegisterNatives(c, m, n) == JNI_OK;
  if (!ok)
    env->ExceptionClear();
  env->DeleteLocalRef(c);
  return ok;
}
}  // namespace

void install_surface_windows(JNIEnv* env) {
  env->GetJavaVM(
      &g_anw_vm);  // for the ANativeWindow_fromSurface producer resolve
  if (jclass sf = env->FindClass("android/view/Surface"); sf != nullptr) {
    g_surface_ctx_fid = env->GetFieldID(sf, "mNativeObject",
                                        "J");  // producer resolve (fromSurface)
    env->DeleteLocalRef(sf);
  }
  if (env->ExceptionCheck())
    env->ExceptionClear();
  // Back libandroid's ANativeWindow_* (producer side) with these readers'
  // BufferQueues. Setting the host ops is enough; the loader points
  // ANativeWindow_fromSurface/lock/unlockAndPost at %fs-aware trampolines that
  // call them (bionic_runtime), and the trampolines self-guard until this runs.
  ndk::set_anw_ops(&anw_from_surface, &anw_lock, &anw_unlock_post,
                   &anw_geometry);
}

void register_image_reader_natives(JNIEnv* env) {
  if (env == nullptr)
    return;
  install_surface_windows(env);
  jclass rc = env->FindClass("android/media/ImageReader");
  if (rc == nullptr) {
    env->ExceptionClear();
    return;
  }  // no framework -> nothing to do
  g_reader_cls = static_cast<jclass>(env->NewGlobalRef(rc));
  g_ctx_fid = env->GetFieldID(rc, "mNativeContext", "J");
  g_post_event = env->GetStaticMethodID(rc, "postEventFromNative",
                                        "(Ljava/lang/Object;)V");
  if (env->ExceptionCheck())
    env->ExceptionClear();
  env->DeleteLocalRef(rc);

  if (jclass si = env->FindClass("android/media/ImageReader$SurfaceImage");
      si != nullptr) {
    g_img_buf_fid = env->GetFieldID(si, "mNativeBuffer", "J");
    g_img_ts_fid = env->GetFieldID(si, "mTimestamp", "J");
    if (env->ExceptionCheck())
      env->ExceptionClear();
    env->DeleteLocalRef(si);
  }
  if (jclass hb = env->FindClass("android/hardware/HardwareBuffer");
      hb != nullptr) {
    g_hb_cls = static_cast<jclass>(env->NewGlobalRef(hb));
    g_hb_ctor = env->GetMethodID(hb, "<init>", "(J)V");
    if (env->ExceptionCheck())
      env->ExceptionClear();
    env->DeleteLocalRef(hb);
  }
  if (jclass sf = env->FindClass("android/view/Surface"); sf != nullptr) {
    g_surface_cls = static_cast<jclass>(env->NewGlobalRef(sf));
    g_surface_ctor =
        env->GetMethodID(sf, "<init>", "(J)V");  // private, pure-Java
    if (env->ExceptionCheck())
      env->ExceptionClear();
    env->DeleteLocalRef(sf);
  }

  static const JNINativeMethod ir_m[] = {
      {const_cast<char*>("nativeClassInit"), const_cast<char*>("()V"),
       reinterpret_cast<void*>(&IR_nativeClassInit)},
      {const_cast<char*>("nativeInit"),
       const_cast<char*>("(Ljava/lang/Object;IIIJII)V"),
       reinterpret_cast<void*>(&IR_nativeInit)},
      {const_cast<char*>("nativeClose"), const_cast<char*>("()V"),
       reinterpret_cast<void*>(&IR_nativeClose)},
      {const_cast<char*>("nativeReleaseImage"),
       const_cast<char*>("(Landroid/media/Image;)V"),
       reinterpret_cast<void*>(&IR_nativeReleaseImage)},
      {const_cast<char*>("nativeGetSurface"),
       const_cast<char*>("()Landroid/view/Surface;"),
       reinterpret_cast<void*>(&IR_nativeGetSurface)},
      {const_cast<char*>("nativeDetachImage"),
       const_cast<char*>("(Landroid/media/Image;)I"),
       reinterpret_cast<void*>(&IR_nativeDetachImage)},
      {const_cast<char*>("nativeDiscardFreeBuffers"), const_cast<char*>("()V"),
       reinterpret_cast<void*>(&IR_nativeDiscardFreeBuffers)},
      {const_cast<char*>("nativeImageSetup"),
       const_cast<char*>("(Landroid/media/Image;Z)I"),
       reinterpret_cast<void*>(&IR_nativeImageSetup)},
      {const_cast<char*>("nativeCreateImagePlanes"),
       const_cast<char*>("(ILandroid/graphics/GraphicBuffer;IIIIII)[Landroid/"
                         "media/ImageReader$ImagePlane;"),
       reinterpret_cast<void*>(&IR_nativeCreateImagePlanes)},
      {const_cast<char*>("nativeUnlockGraphicBuffer"),
       const_cast<char*>("(Landroid/graphics/GraphicBuffer;)V"),
       reinterpret_cast<void*>(&IR_nativeUnlockGraphicBuffer)},
  };
  const bool ir_ok = bind(env, "android/media/ImageReader", ir_m, 10);

  static const JNINativeMethod si_m[] = {
      {const_cast<char*>("nativeCreatePlanes"),
       const_cast<char*>(
           "(IIJ)[Landroid/media/ImageReader$SurfaceImage$SurfacePlane;"),
       reinterpret_cast<void*>(&SI_nativeCreatePlanes)},
      {const_cast<char*>("nativeGetWidth"), const_cast<char*>("()I"),
       reinterpret_cast<void*>(&SI_nativeGetWidth)},
      {const_cast<char*>("nativeGetHeight"), const_cast<char*>("()I"),
       reinterpret_cast<void*>(&SI_nativeGetHeight)},
      {const_cast<char*>("nativeGetFormat"), const_cast<char*>("(I)I"),
       reinterpret_cast<void*>(&SI_nativeGetFormat)},
      {const_cast<char*>("nativeGetFenceFd"), const_cast<char*>("()I"),
       reinterpret_cast<void*>(&SI_nativeGetFenceFd)},
      {const_cast<char*>("nativeGetHardwareBuffer"),
       const_cast<char*>("()Landroid/hardware/HardwareBuffer;"),
       reinterpret_cast<void*>(&SI_nativeGetHardwareBuffer)},
  };
  const bool si_ok =
      bind(env, "android/media/ImageReader$SurfaceImage", si_m, 6);

  static const JNINativeMethod pfu_m[] = {
      {const_cast<char*>("nativeGetHalFormat"), const_cast<char*>("(I)I"),
       reinterpret_cast<void*>(&PFU_nativeGetHalFormat)},
      {const_cast<char*>("nativeGetHalDataspace"), const_cast<char*>("(I)I"),
       reinterpret_cast<void*>(&PFU_nativeGetHalDataspace)},
      {const_cast<char*>("nativeGetPublicFormat"), const_cast<char*>("(II)I"),
       reinterpret_cast<void*>(&PFU_nativeGetPublicFormat)},
  };
  const bool pfu_ok = bind(env, "android/media/PublicFormatUtils", pfu_m, 3);

  log::write((ir_ok && si_ok && pfu_ok) ? log::Level::Info : log::Level::Warn,
             kTag,
             (ir_ok && si_ok && pfu_ok)
                 ? "ImageReader + SurfaceImage + PublicFormatUtils natives "
                   "bound (consumer path)"
                 : "ImageReader native bind incomplete");
}

std::atomic<TextureSizeFn> g_texture_size{nullptr};

SurfaceShape surface_shape(JNIEnv* env, jobject surface) {
  SurfaceShape s;
  auto* ctx = reinterpret_cast<ReaderCtx*>(
      image_reader_surface_native_object(env, surface));
  std::lock_guard<std::mutex> lk(g_readers_mu);
  if (g_readers.count(ctx) == 0)
    return s;
  if (ctx->format != 0) {  // an ImageReader's
    s.format = ctx->format;
    s.width = ctx->width;
    s.height = ctx->height;
    s.usage = ctx->usage;
  } else if (ctx->queue) {
    s.width = static_cast<int>(ctx->queue->width());
    s.height = static_cast<int>(ctx->queue->height());
  }
  return s;
}

namespace {
jint JNICALL SU_type(JNIEnv* env, jclass, jobject surface) {
  const int f = surface_shape(env, surface).format;
  return f == kFormatJpeg ? kFormatBlob : f;
}
jint JNICALL SU_dataspace(JNIEnv* env, jclass, jobject surface) {
  const int f = surface_shape(env, surface).format;
  // HAL_DATASPACE_V0_JFIF, which tells a JPEG from another BLOB.
  return f == kFormatJpeg || f == kFormatBlob ? 0x8c20000 : 0;
}
jlong JNICALL SU_usage(JNIEnv* env, jclass, jobject surface) {
  return surface_shape(env, surface).usage;
}
jint JNICALL SU_dimens(JNIEnv* env, jclass, jobject surface, jintArray out) {
  SurfaceShape s = surface_shape(env, surface);
  int w = 0, h = 0;
  if (const TextureSizeFn size = g_texture_size.load();
      size != nullptr &&
      size(env, image_reader_surface_native_object(env, surface), &w, &h)) {
    s.width = w;
    s.height = h;
  }
  const jint size[2] = {s.width, s.height};
  env->SetIntArrayRegion(out, 0, 2, size);
  return 0;
}
jlong JNICALL SU_id(JNIEnv* env, jclass, jobject surface) {
  return image_reader_surface_native_object(env, surface);
}

// CameraDeviceUser.nGiveJpeg.
void JNICALL give_jpeg(JNIEnv* env,
                       jclass,
                       jobject surface,
                       jbyteArray jpeg,
                       jint w,
                       jint h,
                       jlong timestamp) {
  const ByteReader to = image_reader_bytes(env, surface);
  if (!to.push || to.format != kFormatJpeg || jpeg == nullptr)
    return;  // closed meanwhile
  auto image = std::make_unique<ImageBytes>();
  const jsize size = env->GetArrayLength(jpeg);
  image->data.resize(static_cast<std::size_t>(size));
  env->GetByteArrayRegion(jpeg, 0, size,
                          reinterpret_cast<jbyte*>(image->data.data()));
  image->width = static_cast<unsigned>(w);
  image->height = static_cast<unsigned>(h);
  image->format = kFormatJpeg;
  image->timestamp = timestamp;
  image->planes = {{0, image->data.size(), 0, 0}};
  to.push(std::move(image));
}
}  // namespace

void image_reader_set_texture_size(TextureSizeFn fn) {
  g_texture_size.store(fn);
}

void register_camera_surface_natives(JNIEnv* env) {
  static const JNINativeMethod utils[] = {
      {const_cast<char*>("nativeDetectSurfaceType"),
       const_cast<char*>("(Landroid/view/Surface;)I"),
       reinterpret_cast<void*>(&SU_type)},
      {const_cast<char*>("nativeDetectSurfaceDataspace"),
       const_cast<char*>("(Landroid/view/Surface;)I"),
       reinterpret_cast<void*>(&SU_dataspace)},
      {const_cast<char*>("nativeDetectSurfaceUsageFlags"),
       const_cast<char*>("(Landroid/view/Surface;)J"),
       reinterpret_cast<void*>(&SU_usage)},
      {const_cast<char*>("nativeDetectSurfaceDimens"),
       const_cast<char*>("(Landroid/view/Surface;[I)I"),
       reinterpret_cast<void*>(&SU_dimens)},
      {const_cast<char*>("nativeGetSurfaceId"),
       const_cast<char*>("(Landroid/view/Surface;)J"),
       reinterpret_cast<void*>(&SU_id)},
  };
  static const JNINativeMethod give = {
      const_cast<char*>("nGiveJpeg"),
      const_cast<char*>("(Landroid/view/Surface;[BIIJ)V"),
      reinterpret_cast<void*>(&give_jpeg)};
  const bool ok =
      bind(env, "android/hardware/camera2/utils/SurfaceUtils", utils, 5) &&
      bind(env, "org/acl/internal/CameraDeviceUser", &give, 1);
  if (!ok)
    log::w(kTag, "camera2: a native method was not bound");
}

ByteReader image_reader_bytes(JNIEnv* env, jobject surface) {
  ByteReader r;
  if (env == nullptr || surface == nullptr || g_surface_ctx_fid == nullptr)
    return r;
  auto* ctx = reinterpret_cast<ReaderCtx*>(
      env->GetLongField(surface, g_surface_ctx_fid));
  std::lock_guard<std::mutex> lk(g_readers_mu);
  if (g_readers.count(ctx) == 0 || ctx->weak_self == nullptr)
    return r;
  r.format = ctx->format == kFormatBlob ? kFormatJpeg : ctx->format;
  if (r.format != kFormatJpeg && r.format != kFormatYuv)
    return r;
  // Its own reference to the WeakReference: the reader may be closed first.
  auto weak = std::shared_ptr<_jobject>(
      env->NewGlobalRef(ctx->weak_self), [vm = ctx->vm](jobject o) {
        JNIEnv* e = nullptr;
        const bool there =
            vm->GetEnv(reinterpret_cast<void**>(&e), JNI_VERSION_1_6) == JNI_OK;
        if (there || vm->AttachCurrentThread(reinterpret_cast<void**>(&e),
                                             nullptr) == JNI_OK)
          e->DeleteGlobalRef(o);
        if (!there)
          vm->DetachCurrentThread();
      });
  r.push = [images = ctx->bytes, vm = ctx->vm,
            weak](std::unique_ptr<ImageBytes> image) {
    {
      std::lock_guard<std::mutex> images_lk(images->mu);
      if (images->closed)
        return;
      // An app that falls behind loses the oldest, not the newest.
      if (images->ready.size() >= images->most)
        images->ready.pop_front();
      images->ready.push_back(std::move(image));
    }
    post_image(vm, weak.get());
  };
  return r;
}

gfx::BufferQueue* image_reader_queue_from_surface(JNIEnv* env,
                                                  jobject surface) {
  if (env == nullptr || surface == nullptr || g_surface_ctx_fid == nullptr)
    return nullptr;
  const jlong no = env->GetLongField(
      surface, g_surface_ctx_fid);  // Surface.mNativeObject == ReaderCtx
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return nullptr;
  }
  auto* ctx = reinterpret_cast<ReaderCtx*>(no);
  return reader_live(ctx) ? ctx->queue.get() : nullptr;
}

jlong image_reader_surface_native_object(JNIEnv* env, jobject surface) {
  if (env == nullptr || surface == nullptr)
    return 0;
  // The field's id is looked up here when no reader has been made yet: an app
  // with a GL view and no ImageReader asks before the natives are registered.
  jfieldID fid = g_surface_ctx_fid;
  if (fid == nullptr) {
    if (jclass cls = env->GetObjectClass(surface)) {
      fid = env->GetFieldID(cls, "mNativeObject", "J");
      env->DeleteLocalRef(cls);
    }
    if (env->ExceptionCheck())
      env->ExceptionClear();
    if (fid == nullptr)
      return 0;
  }
  const jlong no = env->GetLongField(surface, fid);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return 0;
  }
  return no;
}

jlong image_reader_texture_from_surface(JNIEnv* env, jobject surface) {
  if (env == nullptr || surface == nullptr || g_surface_ctx_fid == nullptr)
    return 0;
  const jlong no = env->GetLongField(surface, g_surface_ctx_fid);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return 0;
  }
  return image_reader_texture_of(no);
}

jlong image_reader_texture_of(jlong native_object) {
  auto* ctx = reinterpret_cast<ReaderCtx*>(native_object);
  return reader_live(ctx) ? ctx->surface_texture_id : 0;
}

jlong image_reader_make_producer(JNIEnv* env,
                                 int w,
                                 int h,
                                 jlong surface_texture_id) {
  if (env == nullptr)
    return 0;
  if (w <= 0)
    w = 64;
  if (h <= 0)
    h = 64;
  // The pool geometry here is nominal: the MediaCodec output path uses
  // queue_imported() (external decoder AHBs at the real frame size), so this
  // only sizes the (unused) dequeue pool. R8G8B8A8 + GPU sampled/color-output
  // usage, a tiny pool.
  std::string err;
  auto q = gfx::BufferQueue::create(
      static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h),
      /*R8G8B8A8_UNORM*/ 1u,
      /*GPU_SAMPLED_IMAGE|GPU_COLOR_OUTPUT*/ 0x300ull, /*count*/ 2, &err);
  if (!q) {
    log::w(kTag, "make_producer {}x{} failed: {}", w, h, err);
    return 0;
  }
  auto* ctx = new ReaderCtx();
  ctx->queue = std::move(q);
  ctx->surface_texture_id = surface_texture_id;
  ctx->of_view = surface_texture_id == 0;
  env->GetJavaVM(&ctx->vm);
  {
    std::lock_guard<std::mutex> lk(g_readers_mu);
    g_readers.insert(ctx);
  }
  log::i(kTag,
         "make_producer {}x{} -> ReaderCtx (MediaCodec-decodable Surface{})", w,
         h, surface_texture_id != 0 ? ", for a SurfaceTexture" : "");
  return reinterpret_cast<jlong>(ctx);
}

// ── NDK image readers (libmediandk's AImageReader, acl_image_reader.h) ─────
// The calls arrive on the app's threads with the host %fs restored.
namespace {
void* ndk_reader_create(std::int32_t w, std::int32_t h, std::uint64_t usage) {
  // The pool is nominal, as make_producer's is: a decoder's frames come in
  // by queue_imported() at their own size.
  std::string err;
  auto q = gfx::BufferQueue::create(
      static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h),
      /*R8G8B8A8_UNORM*/ 1u, usage | /*GPU_SAMPLED_IMAGE*/ 0x100ull,
      /*count*/ 1, &err);
  if (!q) {
    log::w(kTag, "NDK reader {}x{} failed: {}", w, h, err);
    return nullptr;
  }
  auto* ctx = new ReaderCtx();
  ctx->queue = std::move(q);
  ctx->ndk = true;
  ctx->vm = g_anw_vm;
  ReaderCtx* c = ctx;
  ctx->queue->set_on_frame_available([c] {
    {
      std::lock_guard<std::mutex> lk(c->frame_mu);
      c->frame_arrived = true;
    }
    c->frame_cv.notify_one();
  });
  {
    std::lock_guard<std::mutex> lk(g_readers_mu);
    g_readers.insert(ctx);
  }
  log::i(kTag, "NDK reader {}x{} -> ReaderCtx", w, h);
  return ctx;
}

void ndk_reader_destroy(void* reader) {
  auto* ctx = static_cast<ReaderCtx*>(reader);
  {
    std::lock_guard<std::mutex> lk(g_readers_mu);
    if (g_readers.erase(ctx) == 0)
      return;
  }
  delete ctx;
}

void* ndk_reader_surface(void* reader) {
  auto* ctx = static_cast<ReaderCtx*>(reader);
  if (!reader_live(ctx) || g_anw_vm == nullptr)
    return nullptr;
  JNIEnv* env = nullptr;
  if (g_anw_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) !=
      JNI_OK)
    return nullptr;
  // The Surface class is looked up here when no Java reader has been made
  // yet, which is when register_image_reader_natives does it.
  jclass cls = g_surface_cls;
  jmethodID ctor = g_surface_ctor;
  jclass local = nullptr;
  if (cls == nullptr || ctor == nullptr) {
    local = env->FindClass("android/view/Surface");
    ctor =
        local != nullptr ? env->GetMethodID(local, "<init>", "(J)V") : nullptr;
    cls = local;
  }
  jobject surf = nullptr;
  if (cls != nullptr && ctor != nullptr) {
    jvalue a;
    a.j = reinterpret_cast<jlong>(ctx);
    surf = env->NewObjectA(cls, ctor, &a);
  }
  if (env->ExceptionCheck())
    env->ExceptionClear();
  if (local != nullptr)
    env->DeleteLocalRef(local);
  return surf;
}

void* ndk_reader_acquire(void* reader) {
  auto* ctx = static_cast<ReaderCtx*>(reader);
  return reader_live(ctx) ? ctx->queue->acquire_latest() : nullptr;
}

void ndk_reader_release(void* reader, void* buffer) {
  auto* ctx = static_cast<ReaderCtx*>(reader);
  if (reader_live(ctx) && buffer != nullptr)
    ctx->queue->release(static_cast<::AHardwareBuffer*>(buffer));
}

int ndk_reader_wait(void* reader, int timeout_ms) {
  auto* ctx = static_cast<ReaderCtx*>(reader);
  if (!reader_live(ctx))
    return 0;
  std::unique_lock<std::mutex> lk(ctx->frame_mu);
  if (!ctx->frame_cv.wait_for(lk, std::chrono::milliseconds(timeout_ms),
                              [ctx] { return ctx->frame_arrived; }))
    return 0;
  ctx->frame_arrived = false;
  return 1;
}

void ndk_reader_picture(void* buffer, std::int32_t* w, std::int32_t* h) {
  const auto* b = static_cast<const ::AHardwareBuffer*>(buffer);
  ::AHardwareBuffer_Desc d{};
  if (b != nullptr)
    gfx::ahb_describe(b, &d);
  std::uint32_t pw = d.width, ph = d.height;
  if (b != nullptr && b->buffer && b->buffer->frame().width != 0) {
    pw = b->buffer->frame().width;
    ph = b->buffer->frame().height;
  }
  if (w != nullptr)
    *w = static_cast<std::int32_t>(pw);
  if (h != nullptr)
    *h = static_cast<std::int32_t>(ph);
}

constexpr acl_image_reader_ops kNdkReaderOps = {
    &ndk_reader_create,  &ndk_reader_destroy, &ndk_reader_surface,
    &ndk_reader_acquire, &ndk_reader_release, &ndk_reader_wait,
    &ndk_reader_picture,
};
}  // namespace

void install_ndk_image_readers(JavaVM* vm) {
  if (vm == nullptr)
    return;
  g_anw_vm = vm;
  ndk::set_image_reader_ops(&kNdkReaderOps);
}

bool image_reader_window_size(const void* window, int* w, int* h) {
  std::lock_guard<std::mutex> lk(g_readers_mu);
  for (const ReaderCtx* ctx : g_readers) {
    if (ctx != window)
      continue;
    if (w != nullptr)
      *w = ctx->width;
    if (h != nullptr)
      *h = ctx->height;
    return true;
  }
  return false;
}

bool image_reader_window_queue(const void* window,
                               ::AHardwareBuffer* frame,
                               std::function<void()> on_done) {
  if (!image_reader_window_size(window, nullptr, nullptr))
    return false;
  Poster& p = poster();
  {
    std::lock_guard<std::mutex> lk(p.mu);
    p.frames.push_back({window, frame, std::move(on_done)});
  }
  p.cv.notify_one();
  return true;
}

bool image_reader_queue_wants_rgb(const gfx::BufferQueue* queue) {
  std::lock_guard<std::mutex> lk(g_readers_mu);
  for (const ReaderCtx* ctx : g_readers) {
    if (ctx->queue.get() == queue)
      return ctx->ndk;
  }
  return false;
}

}  // namespace acl::runtime

#endif  // ACL_HAVE_GL
