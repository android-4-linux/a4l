// SPDX-License-Identifier: Apache-2.0
// Provenance: docs/framework-bootstrap.md §A3; JNI Functions docs
// (RegisterNatives, GetStringUTFChars). android.util.Log priority model from
// Android SDK docs (also mirrored by acl::log::Level). No GPL-3.0 sources.
//
// The JNI "native underside": a4l C++ implementations of android.* native
// methods, registered against the vendored framework classes on the boot
// classpath. This is the seam by which the Java framework reaches the a4l
// native core (svc/, gfx/, wm/, log/). G2.b wires the first one:
// android.util.Log
// -> acl::log.

#include "runtime/framework_natives.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <linux/sync_file.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>  // SYS_gettid
#include <time.h>
#include <unistd.h>  // syscall

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "audio/audio.h"
#include "gfx/ahardware_buffer.h"  // android.hardware.HardwareBuffer -> gfx AHardwareBuffer
#include "gfx/gfx.h"
#include "log/log.h"
#include "runtime/local_socket_jni.h"
#include "svc/svc.h"

namespace acl::runtime {
namespace {

std::string to_utf8(JNIEnv* env, jstring s) {
  if (s == nullptr)
    return {};
  const char* chars = env->GetStringUTFChars(s, nullptr);
  std::string out(chars != nullptr ? chars : "");
  if (chars != nullptr)
    env->ReleaseStringUTFChars(s, chars);
  return out;
}

// android.util.Log.write0(priority, tag, msg) -> acl::log::write. Priorities
// are identical between android.util.Log and acl::log::Level (2..7).
jint JNICALL Log_write0(JNIEnv* env,
                        jclass /*cls*/,
                        jint priority,
                        jstring tag,
                        jstring msg) {
  const std::string tag_s = to_utf8(env, tag);
  const std::string msg_s = to_utf8(env, msg);
  int p = priority;
  if (p < static_cast<int>(log::Level::Verbose))
    p = static_cast<int>(log::Level::Verbose);
  if (p > static_cast<int>(log::Level::Fatal))
    p = static_cast<int>(log::Level::Fatal);
  log::write(static_cast<log::Level>(p), tag_s, msg_s);
  return static_cast<jint>(msg_s.size());
}

// android.util.Log.println_native(bufID, priority, tag, msg) ->
// acl::log::write. The buffer (main, radio, system...) is not kept: there is
// one log here.
jint JNICALL Log_println_native(JNIEnv* env,
                                jclass cls,
                                jint /*buf_id*/,
                                jint priority,
                                jstring tag,
                                jstring msg) {
  if (msg == nullptr) {  // as the framework's own does
    if (jclass npe = env->FindClass("java/lang/NullPointerException")) {
      env->ThrowNew(npe, "println needs a message");
    }
    return -1;
  }
  return Log_write0(env, cls, priority, tag, msg);
}

// The path of the library that `address` is in, or "?".
std::string library_of(void* address) {
  Dl_info info{};
  if (::dladdr(address, &info) != 0 && info.dli_fname != nullptr) {
    return info.dli_fname;
  }
  return "?";
}

// --- android.media.AudioTrack: 16-bit PCM -> acl::audio::Sink ---------------
// The sink pointer is carried across JNI as the AudioTrack.nativeHandle jlong.

jlong JNICALL AudioTrack_nativeOpen(JNIEnv* /*env*/,
                                    jclass /*cls*/,
                                    jint sample_rate,
                                    jint channels) {
  auto sink = audio::make_sink();
  audio::Format fmt{sample_rate, channels};
  if (!sink->open(fmt)) {
    // A selected device backend (e.g. PipeWire with no reachable daemon) failed
    // to open; fall back to the deterministic null sink so playback degrades to
    // a frame count instead of failing or hanging.
    log::write(log::Level::Warn, "acl.audio",
               "AudioTrack open failed; falling back to null sink");
    sink = audio::make_null_sink();
    sink->open(fmt);
  }
  return reinterpret_cast<jlong>(sink.release());  // handle owns the sink
}

jint JNICALL AudioTrack_nativeWrite(JNIEnv* env,
                                    jclass /*cls*/,
                                    jlong handle,
                                    jshortArray data,
                                    jint offset,
                                    jint size) {
  auto* sink = reinterpret_cast<audio::Sink*>(handle);
  if (sink == nullptr || data == nullptr || size <= 0)
    return 0;
  const jsize len = env->GetArrayLength(data);
  if (offset < 0 || size > len - offset)
    return -1;  // AudioTrack.ERROR_BAD_VALUE-ish
  jshort* elems = env->GetShortArrayElements(data, nullptr);
  if (elems == nullptr)
    return 0;
  const int written =
      sink->write(reinterpret_cast<std::int16_t*>(elems) + offset, size);
  env->ReleaseShortArrayElements(data, elems,
                                 JNI_ABORT);  // read-only, no copy-back
  return written;
}

void JNICALL AudioTrack_nativeStart(JNIEnv* /*env*/,
                                    jclass /*cls*/,
                                    jlong /*handle*/) {
  // The sink streams as data arrives; play() is a no-op for this backend.
}

void JNICALL AudioTrack_nativeStop(JNIEnv* /*env*/,
                                   jclass /*cls*/,
                                   jlong handle) {
  if (auto* sink = reinterpret_cast<audio::Sink*>(handle))
    sink->drain();
}

void JNICALL AudioTrack_nativeRelease(JNIEnv* /*env*/,
                                      jclass /*cls*/,
                                      jlong handle) {
  if (auto* sink = reinterpret_cast<audio::Sink*>(handle)) {
    sink->close();
    delete sink;
  }
}

// --- android.media.AudioManager -> acl::svc::AudioService (in-process hub) ---
jint JNICALL AudioManager_getStreamVolume(JNIEnv* /*e*/,
                                          jclass /*c*/,
                                          jint stream) {
  return svc::audio().stream_volume(stream);
}
void JNICALL AudioManager_setStreamVolume(JNIEnv* /*e*/,
                                          jclass /*c*/,
                                          jint stream,
                                          jint index) {
  svc::audio().set_stream_volume(stream, index);
}
jint JNICALL AudioManager_getStreamMaxVolume(JNIEnv* /*e*/,
                                             jclass /*c*/,
                                             jint stream) {
  return svc::audio().stream_max_volume(stream);
}
jboolean JNICALL AudioManager_isMusicActive(JNIEnv* /*e*/, jclass /*c*/) {
  return svc::audio().music_active() ? JNI_TRUE : JNI_FALSE;
}

// --- android.content.SharedPreferences(.Editor) ->
// acl::svc::PreferencesService
void JNICALL Prefs_nativePutString(JNIEnv* env,
                                   jclass /*c*/,
                                   jstring name,
                                   jstring key,
                                   jstring value) {
  svc::prefs().put_string(to_utf8(env, name), to_utf8(env, key),
                          to_utf8(env, value));
}
void JNICALL Prefs_nativePutInt(JNIEnv* env,
                                jclass /*c*/,
                                jstring name,
                                jstring key,
                                jint value) {
  svc::prefs().put_int(to_utf8(env, name), to_utf8(env, key), value);
}
jstring JNICALL Prefs_nativeGetString(JNIEnv* env,
                                      jclass /*c*/,
                                      jstring name,
                                      jstring key) {
  const std::string* v =
      svc::prefs().find_string(to_utf8(env, name), to_utf8(env, key));
  return v != nullptr ? env->NewStringUTF(v->c_str())
                      : nullptr;  // null -> shim uses default
}
jint JNICALL Prefs_nativeGetInt(JNIEnv* env,
                                jclass /*c*/,
                                jstring name,
                                jstring key,
                                jint def_value) {
  return svc::prefs().get_int(to_utf8(env, name), to_utf8(env, key), def_value);
}

// --- ActivityManager / WindowManager.Display / MediaSessionManager -> svc/
// ------
jint JNICALL ActivityManager_getMemoryClass(JNIEnv*, jclass) {
  return svc::activity().memory_class();
}
jboolean JNICALL ActivityManager_isLowRamDevice(JNIEnv*, jclass) {
  return svc::activity().low_ram_device() ? JNI_TRUE : JNI_FALSE;
}
jint JNICALL Display_getWidth(JNIEnv*, jclass) {
  return svc::window().display_width();
}
jint JNICALL Display_getHeight(JNIEnv*, jclass) {
  return svc::window().display_height();
}
jint JNICALL Display_getRotation(JNIEnv*, jclass) {
  return svc::window().rotation();
}
jint JNICALL MediaSessionManager_activeCount(JNIEnv*, jclass) {
  return svc::media_sessions().active_sessions();
}
void JNICALL MediaSession_register(JNIEnv*, jclass) {
  svc::media_sessions().register_session();
}

// --- android.graphics.Bitmap / Canvas -> acl::gfx::Surface ------------------
jlong JNICALL Bitmap_nativeCreate(JNIEnv*, jclass, jint w, jint h) {
  return reinterpret_cast<jlong>(new gfx::Surface(w, h));
}
jint JNICALL Bitmap_nativeGetPixel(JNIEnv*, jclass, jlong ptr, jint x, jint y) {
  auto* s = reinterpret_cast<gfx::Surface*>(ptr);
  return s != nullptr ? static_cast<jint>(s->pixel(x, y)) : 0;
}
void JNICALL Bitmap_nativeDescribe(JNIEnv*, jclass, jlong ptr) {
  auto* s = reinterpret_cast<gfx::Surface*>(ptr);
  if (s == nullptr)
    return;
  log::i("acl.gfx", "bitmap {}x{} pixel(0,0)={:#010x} pixel({},{})={:#010x}",
         s->width(), s->height(), s->pixel(0, 0), s->width() / 2,
         s->height() / 2, s->pixel(s->width() / 2, s->height() / 2));
}
void JNICALL Canvas_nativeDrawColor(JNIEnv*, jclass, jlong ptr, jint color) {
  if (auto* s = reinterpret_cast<gfx::Surface*>(ptr))
    s->draw_color(static_cast<std::uint32_t>(color));
}
void JNICALL Canvas_nativeDrawRect(JNIEnv*,
                                   jclass,
                                   jlong ptr,
                                   jfloat l,
                                   jfloat t,
                                   jfloat r,
                                   jfloat b,
                                   jint color) {
  if (auto* s = reinterpret_cast<gfx::Surface*>(ptr)) {
    s->fill_rect(static_cast<int>(l), static_cast<int>(t), static_cast<int>(r),
                 static_cast<int>(b), static_cast<std::uint32_t>(color));
  }
}

// --- android.hardware.HardwareBuffer (the REAL vendored AOSP class) -> gfx
// AHardwareBuffer ------- a4l vendors the real android.hardware.HardwareBuffer
// (framework-graphics), so we implement its native underside, not a shim.
// mNativeObject is a gfx::AHardwareBuffer* (a refcounted gbm dma-buf).
// Signatures mirror
// frameworks/base/core/java/android/hardware/HardwareBuffer.java (docs/AOSP).
#if ACL_HAVE_GL
::AHardwareBuffer_Desc ahb_desc_of(jlong ptr) {
  ::AHardwareBuffer_Desc d{};
  gfx::ahb_describe(reinterpret_cast<::AHardwareBuffer*>(ptr), &d);
  return d;
}
// The NativeAllocationRegistry free function: releases one ref when the Java
// HardwareBuffer is GC'd. Called on ART's (glibc) cleaner thread, so the free
// is on a valid glibc %fs.
void ahb_native_finalize(void* ptr) {
  gfx::ahb_release(static_cast<::AHardwareBuffer*>(ptr));
}
#endif

// Bitmap.wrapHardwareBuffer. The host's returns null. Flutter's
// FlutterImageView draws the engine's picture this way while a platform view is
// up. Null where the graphics library is not a4l's.
jobject JNICALL Bitmap_wrap_hardware_buffer(JNIEnv* env,
                                            jclass,
                                            jobject hardware_buffer,
                                            jlong /*color space*/) {
#if ACL_HAVE_GL
  // As graphics_jni declares it (st_frame.h): one plane.
  struct AclStFrame {
    int fd;
    std::uint32_t width, height, stride, offset, drm_format;
    std::uint64_t modifier;
  };
  using WrapFn =
      jobject (*)(JNIEnv*, const AclStFrame*, void (*)(void*), void*);
  static const auto wrap = reinterpret_cast<WrapFn>(
      ::dlsym(RTLD_DEFAULT, "acl_graphics_wrap_frame"));
  if (wrap == nullptr || hardware_buffer == nullptr)
    return nullptr;
  jclass cls = env->GetObjectClass(hardware_buffer);
  jfieldID held = env->GetFieldID(cls, "mNativeObject", "J");
  env->DeleteLocalRef(cls);
  if (held == nullptr)
    return nullptr;  // with its exception
  auto* ahb = reinterpret_cast<::AHardwareBuffer*>(
      env->GetLongField(hardware_buffer, held));
  if (ahb == nullptr || !ahb->buffer)
    return nullptr;
  const gfx::DmabufFrame& f = ahb->buffer->frame();
  if (f.fd < 0 || f.plane_count != 1 || f.crop_x != 0 || f.crop_y != 0)
    return nullptr;
  const AclStFrame frame{f.fd,       f.width,      f.height,  f.stride(),
                         f.offset(), f.drm_format, f.modifier};
  gfx::ahb_acquire(ahb);
  return wrap(env, &frame, &ahb_native_finalize, ahb);
#else
  (void)env;
  (void)hardware_buffer;
  return nullptr;
#endif
}

jlong JNICALL HardwareBuffer_nCreateHardwareBuffer(JNIEnv*,
                                                   jclass,
                                                   jint w,
                                                   jint h,
                                                   jint format,
                                                   jint layers,
                                                   jlong usage) {
#if ACL_HAVE_GL
  ::AHardwareBuffer_Desc d{};
  d.width = static_cast<std::uint32_t>(w);
  d.height = static_cast<std::uint32_t>(h);
  d.layers = static_cast<std::uint32_t>(layers);
  d.format = static_cast<std::uint32_t>(format);
  d.usage = static_cast<std::uint64_t>(usage);
  return reinterpret_cast<jlong>(gfx::ahb_allocate(d));
#else
  (void)w;
  (void)h;
  (void)format;
  (void)layers;
  (void)usage;
  return 0;
#endif
}
jlong JNICALL HardwareBuffer_nGetNativeFinalizer(JNIEnv*, jclass) {
#if ACL_HAVE_GL
  return reinterpret_cast<jlong>(&ahb_native_finalize);
#else
  return 0;
#endif
}
jint JNICALL HardwareBuffer_nGetWidth(JNIEnv*, jclass, jlong ptr) {
#if ACL_HAVE_GL
  return static_cast<jint>(ahb_desc_of(ptr).width);
#else
  (void)ptr;
  return 0;
#endif
}
jint JNICALL HardwareBuffer_nGetHeight(JNIEnv*, jclass, jlong ptr) {
#if ACL_HAVE_GL
  return static_cast<jint>(ahb_desc_of(ptr).height);
#else
  (void)ptr;
  return 0;
#endif
}
jint JNICALL HardwareBuffer_nGetFormat(JNIEnv*, jclass, jlong ptr) {
#if ACL_HAVE_GL
  return static_cast<jint>(ahb_desc_of(ptr).format);
#else
  (void)ptr;
  return 0;
#endif
}
jint JNICALL HardwareBuffer_nGetLayers(JNIEnv*, jclass, jlong ptr) {
#if ACL_HAVE_GL
  const jint l = static_cast<jint>(ahb_desc_of(ptr).layers);
  return l > 0 ? l : 1;
#else
  (void)ptr;
  return 1;
#endif
}
jlong JNICALL HardwareBuffer_nGetUsage(JNIEnv*, jclass, jlong ptr) {
#if ACL_HAVE_GL
  return static_cast<jlong>(ahb_desc_of(ptr).usage);
#else
  (void)ptr;
  return 0;
#endif
}
jboolean JNICALL
HardwareBuffer_nIsSupported(JNIEnv*, jclass, jint, jint, jint, jint, jlong) {
  return JNI_TRUE;
}
// @CriticalNative in HardwareBuffer.java: ART passes the declared argument
// and nothing else, no JNIEnv and no class. Taking them here read the handle
// from the wrong register, which held whatever the caller left there.
jlong JNICALL HardwareBuffer_nEstimateSize(jlong ptr) {
#if ACL_HAVE_GL
  if (std::getenv("ACL_IR_DIAG") != nullptr)
    log::write(log::Level::Info, "acl.gfx",
               "nEstimateSize ptr=" + std::to_string(ptr) + " tid=" +
                   std::to_string(static_cast<long>(::syscall(SYS_gettid))));
  const ::AHardwareBuffer_Desc d = ahb_desc_of(ptr);
  return static_cast<jlong>(d.width) * d.height *
         4;  // conservative RGBA estimate
#else
  (void)ptr;
  return 0;
#endif
}
// Not backed (no GraphicBuffer / Parcel marshalling on a4l); exported so the
// class links.
jlong JNICALL HardwareBuffer_nCreateFromGraphicBuffer(JNIEnv*,
                                                      jclass,
                                                      jobject) {
  return 0;
}
void JNICALL HardwareBuffer_nWriteToParcel(JNIEnv*, jclass, jlong, jobject) {}
jlong JNICALL HardwareBuffer_nReadFromParcel(JNIEnv*, jclass, jobject) {
  return 0;
}

// --- android.hardware.SyncFence: a sync_file descriptor, owned by the object
// ------- a4l's own buffers come with none (-1), which is signaled already; an
// app gets a real one from EGLExt.eglDupNativeFenceFDANDROID.
struct SyncFence {
  explicit SyncFence(int f) : fd(f) {}
  ~SyncFence() {
    if (fd >= 0)
      ::close(fd);
  }
  SyncFence(const SyncFence&) = delete;
  SyncFence& operator=(const SyncFence&) = delete;
  const int fd;
};
void syncfence_free(void* p) {
  delete static_cast<SyncFence*>(p);
}
jlong JNICALL SyncFence_nGetDestructor(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(&syncfence_free);
}
jlong JNICALL SyncFence_nCreate(JNIEnv*, jclass, jint fd) {
  return reinterpret_cast<jlong>(new SyncFence(fd));
}
jboolean JNICALL SyncFence_nIsValid(JNIEnv*, jclass, jlong p) {
  return reinterpret_cast<SyncFence*>(p)->fd >= 0 ? JNI_TRUE : JNI_FALSE;
}
jint JNICALL SyncFence_nGetFd(JNIEnv*, jclass, jlong p) {
  return reinterpret_cast<SyncFence*>(p)->fd;
}
// A negative timeout waits for as long as it takes.
jboolean JNICALL SyncFence_nWait(JNIEnv*, jclass, jlong p, jlong timeout_ns) {
  const int fd = reinterpret_cast<SyncFence*>(p)->fd;
  if (fd < 0)
    return JNI_TRUE;
  using Clock = std::chrono::steady_clock;
  const auto start = Clock::now();
  for (;;) {
    timespec left{};
    if (timeout_ns >= 0) {
      const jlong gone = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             Clock::now() - start)
                             .count();
      const jlong ns = std::max<jlong>(0, timeout_ns - gone);
      left.tv_sec = ns / 1000000000;
      left.tv_nsec = ns % 1000000000;
    }
    pollfd pfd{fd, POLLIN, 0};
    const int n = ::ppoll(&pfd, 1, timeout_ns >= 0 ? &left : nullptr, nullptr);
    if (n > 0)
      return (pfd.revents & (POLLERR | POLLNVAL)) == 0 ? JNI_TRUE : JNI_FALSE;
    if (n == 0 || errno != EINTR)
      return JNI_FALSE;
  }
}
// SIGNAL_TIME_INVALID (-1) without a fence, SIGNAL_TIME_PENDING until it
// signals, then the time of its last part.
jlong JNICALL SyncFence_nGetSignalTime(JNIEnv*, jclass, jlong p) {
  const int fd = reinterpret_cast<SyncFence*>(p)->fd;
  sync_file_info info{};
  if (fd < 0 || ::ioctl(fd, SYNC_IOC_FILE_INFO, &info) != 0)
    return -1;
  if (info.status == 0)
    return std::numeric_limits<jlong>::max();
  std::vector<sync_fence_info> parts(info.num_fences);
  info = {};
  info.num_fences = static_cast<__u32>(parts.size());
  info.sync_fence_info = reinterpret_cast<__u64>(parts.data());
  if (::ioctl(fd, SYNC_IOC_FILE_INFO, &info) != 0)
    return -1;
  jlong at = 0;
  for (const sync_fence_info& f : parts)
    at = std::max(at, static_cast<jlong>(f.timestamp_ns));
  return at;
}

// --- android.os.SharedMemory, on a memfd as ASharedMemory is
// (acl_libandroid.c): the host has no /dev/ashmem. What ashmem calls the
// region's protection is the memfd's seals: write access can be taken away, for
// good.
#ifndef F_SEAL_FUTURE_WRITE
#define F_SEAL_FUTURE_WRITE 0x0010  // Linux 5.1
#endif

// FileDescriptor's int field. Null with an exception pending where there is
// none.
jfieldID fd_field(JNIEnv* env, jclass* cls) {
  *cls = env->FindClass("java/io/FileDescriptor");
  return *cls != nullptr ? env->GetFieldID(*cls, "descriptor", "I") : nullptr;
}
int fd_of(JNIEnv* env, jobject desc) {
  jclass cls = nullptr;
  jfieldID f = desc != nullptr ? fd_field(env, &cls) : nullptr;
  const int fd = f != nullptr ? env->GetIntField(desc, f) : -1;
  env->DeleteLocalRef(cls);
  return fd;
}

void throw_errno(JNIEnv* env, const char* what, int err) {
  jclass cls = env->FindClass("android/system/ErrnoException");
  jmethodID init =
      cls != nullptr ? env->GetMethodID(cls, "<init>", "(Ljava/lang/String;I)V")
                     : nullptr;
  jstring text = init != nullptr ? env->NewStringUTF(what) : nullptr;
  if (text == nullptr)
    return;  // what stopped it is pending
  if (auto e = static_cast<jthrowable>(env->NewObject(cls, init, text, err)))
    env->Throw(e);
}

jobject JNICALL SharedMemory_nCreate(JNIEnv* env,
                                     jclass,
                                     jstring name,
                                     jint size) {
  const std::string n = to_utf8(env, name);
  const int fd = ::memfd_create(n.empty() ? "SharedMemory" : n.c_str(),
                                MFD_CLOEXEC | MFD_ALLOW_SEALING);
  if (fd < 0 || ::ftruncate(fd, size) != 0) {
    const int err = errno;
    if (fd >= 0)
      ::close(fd);
    throw_errno(env, "SharedMemory_create", err);
    return nullptr;
  }
  jclass cls = nullptr;
  jfieldID f = fd_field(env, &cls);
  jmethodID init =
      f != nullptr ? env->GetMethodID(cls, "<init>", "()V") : nullptr;
  jobject desc = init != nullptr ? env->NewObject(cls, init) : nullptr;
  if (desc == nullptr)
    ::close(fd);
  else
    env->SetIntField(desc, f, fd);
  return desc;
}

// -1 for what is not shared memory: only a memfd has seals to ask for.
jint JNICALL SharedMemory_nGetSize(JNIEnv* env, jclass, jobject desc) {
  const int fd = fd_of(env, desc);
  struct stat st{};
  if (fd < 0 || ::fcntl(fd, F_GET_SEALS) < 0 || ::fstat(fd, &st) != 0)
    return -1;
  constexpr off_t kMax = std::numeric_limits<jint>::max();
  return static_cast<jint>(st.st_size < kMax ? st.st_size : kMax);
}

// 0, or the errno.
jint JNICALL SharedMemory_nSetProt(JNIEnv* env,
                                   jclass,
                                   jobject desc,
                                   jint prot) {
  const int fd = fd_of(env, desc);
  const int seals = fd >= 0 ? ::fcntl(fd, F_GET_SEALS) : -1;
  if (seals < 0)
    return fd >= 0 ? errno : EBADF;
  const bool read_only = (seals & (F_SEAL_FUTURE_WRITE | F_SEAL_WRITE)) != 0;
  if ((prot & PROT_WRITE) != 0)
    return read_only ? EINVAL : 0;  // not given back, as with ashmem
  constexpr int kSize = F_SEAL_SHRINK | F_SEAL_GROW;
  if (read_only || ::fcntl(fd, F_ADD_SEALS, F_SEAL_FUTURE_WRITE | kSize) == 0 ||
      ::fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE | kSize) == 0)
    return 0;
  return errno;
}

// Bind `n` static natives on class `name`; returns false (cleared) if the class
// or registration is absent.
bool bind(JNIEnv* env,
          const char* name,
          const JNINativeMethod* methods,
          int n) {
  jclass cls = env->FindClass(name);
  if (cls == nullptr) {
    env->ExceptionClear();
    return false;
  }
  const bool ok = env->RegisterNatives(cls, methods, n) == JNI_OK;
  if (!ok)
    env->ExceptionClear();
  env->DeleteLocalRef(cls);
  return ok;
}

// android.os.SystemClock — the boot classpath declares these native (the api-33
// stub layer keeps the modifier), and on a device they come from
// libandroid_runtime. Without the real native floor (ADR-0008, ACL_ART_NATIVE)
// nothing binds them, and the very first framework call an app makes tends to
// be one of these: a real app died on "No implementation found for
// android.os.SystemClock.uptimeMillis()" before it reached its own code. They
// are pure clock reads with no device dependency, so a4l can answer them
// honestly on the host.
//
// uptimeMillis is CLOCK_MONOTONIC — Android's contract is "milliseconds since
// boot, not counting deep sleep", and a host has no deep sleep, so monotonic is
// exactly right. elapsedRealtime counts deep sleep too, which likewise makes it
// the same clock here (CLOCK_BOOTTIME on device).
jlong clock_ms(clockid_t id) {
  timespec ts{};
  if (::clock_gettime(id, &ts) != 0)
    return 0;
  return static_cast<jlong>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}
jlong JNICALL SystemClock_uptimeMillis(JNIEnv*, jclass) {
  return clock_ms(CLOCK_MONOTONIC);
}
jlong JNICALL SystemClock_elapsedRealtime(JNIEnv*, jclass) {
  return clock_ms(CLOCK_BOOTTIME);
}
jlong JNICALL SystemClock_elapsedRealtimeNanos(JNIEnv*, jclass) {
  timespec ts{};
  if (::clock_gettime(CLOCK_BOOTTIME, &ts) != 0)
    return 0;
  return static_cast<jlong>(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}
// Per-thread CPU time, as on device (CLOCK_THREAD_CPUTIME_ID).
jlong JNICALL SystemClock_currentThreadTimeMillis(JNIEnv*, jclass) {
  return clock_ms(CLOCK_THREAD_CPUTIME_ID);
}

}  // namespace

// acl-supplied framework natives that the host libandroid_runtime does NOT
// provide (its host build omits graphics-buffer/gralloc natives). Registered in
// BOTH the shim-floor path and the ART-native path (after libandroid_runtime's
// registrars), so classes like the vendored android.hardware. HardwareBuffer
// get their native underside from a4l (backed by gfx::ahb / a gbm dma-buf).
void register_acl_supplemental_natives(JNIEnv* env) {
  if (env == nullptr)
    return;
  const JNINativeMethod hwb_m[] = {
      {const_cast<char*>("nCreateHardwareBuffer"),
       const_cast<char*>("(IIIIJ)J"),
       reinterpret_cast<void*>(&HardwareBuffer_nCreateHardwareBuffer)},
      {const_cast<char*>("nGetNativeFinalizer"), const_cast<char*>("()J"),
       reinterpret_cast<void*>(&HardwareBuffer_nGetNativeFinalizer)},
      {const_cast<char*>("nGetWidth"), const_cast<char*>("(J)I"),
       reinterpret_cast<void*>(&HardwareBuffer_nGetWidth)},
      {const_cast<char*>("nGetHeight"), const_cast<char*>("(J)I"),
       reinterpret_cast<void*>(&HardwareBuffer_nGetHeight)},
      {const_cast<char*>("nGetFormat"), const_cast<char*>("(J)I"),
       reinterpret_cast<void*>(&HardwareBuffer_nGetFormat)},
      {const_cast<char*>("nGetLayers"), const_cast<char*>("(J)I"),
       reinterpret_cast<void*>(&HardwareBuffer_nGetLayers)},
      {const_cast<char*>("nGetUsage"), const_cast<char*>("(J)J"),
       reinterpret_cast<void*>(&HardwareBuffer_nGetUsage)},
      {const_cast<char*>("nIsSupported"), const_cast<char*>("(IIIIJ)Z"),
       reinterpret_cast<void*>(&HardwareBuffer_nIsSupported)},
      {const_cast<char*>("nEstimateSize"), const_cast<char*>("(J)J"),
       reinterpret_cast<void*>(&HardwareBuffer_nEstimateSize)},
      {const_cast<char*>("nCreateFromGraphicBuffer"),
       const_cast<char*>("(Landroid/graphics/GraphicBuffer;)J"),
       reinterpret_cast<void*>(&HardwareBuffer_nCreateFromGraphicBuffer)},
      {const_cast<char*>("nWriteHardwareBufferToParcel"),
       const_cast<char*>("(JLandroid/os/Parcel;)V"),
       reinterpret_cast<void*>(&HardwareBuffer_nWriteToParcel)},
      {const_cast<char*>("nReadHardwareBufferFromParcel"),
       const_cast<char*>("(Landroid/os/Parcel;)J"),
       reinterpret_cast<void*>(&HardwareBuffer_nReadFromParcel)},
  };
  const bool ok = bind(env, "android/hardware/HardwareBuffer", hwb_m, 12);
  log::write(ok ? log::Level::Info : log::Level::Warn, "acl.runtime.jvm",
             ok ? "acl supplemental natives bound: HardwareBuffer (12)"
                : "HardwareBuffer native bind failed (class absent or "
                  "signature mismatch)");
  const JNINativeMethod wrap_m[] = {
      {const_cast<char*>("nativeWrapHardwareBufferBitmap"),
       const_cast<char*>(
           "(Landroid/hardware/HardwareBuffer;J)Landroid/graphics/Bitmap;"),
       reinterpret_cast<void*>(&Bitmap_wrap_hardware_buffer)}};
  (void)bind(env, "android/graphics/Bitmap", wrap_m, 1);
  const JNINativeMethod sf_m[] = {
      {const_cast<char*>("nGetDestructor"), const_cast<char*>("()J"),
       reinterpret_cast<void*>(&SyncFence_nGetDestructor)},
      {const_cast<char*>("nCreate"), const_cast<char*>("(I)J"),
       reinterpret_cast<void*>(&SyncFence_nCreate)},
      {const_cast<char*>("nIsValid"), const_cast<char*>("(J)Z"),
       reinterpret_cast<void*>(&SyncFence_nIsValid)},
      {const_cast<char*>("nGetFd"), const_cast<char*>("(J)I"),
       reinterpret_cast<void*>(&SyncFence_nGetFd)},
      {const_cast<char*>("nWait"), const_cast<char*>("(JJ)Z"),
       reinterpret_cast<void*>(&SyncFence_nWait)},
      {const_cast<char*>("nGetSignalTime"), const_cast<char*>("(J)J"),
       reinterpret_cast<void*>(&SyncFence_nGetSignalTime)},
  };
  bind(env, "android/hardware/SyncFence", sf_m, 6);
  const JNINativeMethod sm_m[] = {
      {const_cast<char*>("nCreate"),
       const_cast<char*>("(Ljava/lang/String;I)Ljava/io/FileDescriptor;"),
       reinterpret_cast<void*>(&SharedMemory_nCreate)},
      {const_cast<char*>("nGetSize"),
       const_cast<char*>("(Ljava/io/FileDescriptor;)I"),
       reinterpret_cast<void*>(&SharedMemory_nGetSize)},
      {const_cast<char*>("nSetProt"),
       const_cast<char*>("(Ljava/io/FileDescriptor;I)I"),
       reinterpret_cast<void*>(&SharedMemory_nSetProt)},
  };
  bind(env, "android/os/SharedMemory", sm_m, 3);
  register_local_socket_natives(env);
  // NB: android.media.ImageReader natives are NOT registered here — its
  // <clinit> loadLibrary( "media_jni") is intercepted in jvm_vm's nativeLoad
  // override (which calls register_image_reader_natives before nativeClassInit
  // runs), matching the real lib's JNI_OnLoad.
}

void route_displaced_android_log(JNIEnv* env) {
  if (env == nullptr) {
    return;
  }
  // android.util.Log's native calls liblog's __android_log_buf_write. ART's
  // liblog is loaded with libandroid_runtime, after the process has started;
  // a system library may have brought in a liblog of the system's by then,
  // and the first one loaded is the one the call binds to.
  constexpr const char* kWrite = "__android_log_buf_write";
  void* art_liblog = ::dlopen("liblog.so", RTLD_NOLOAD | RTLD_LAZY);
  if (art_liblog == nullptr) {
    return;
  }
  void* own = ::dlsym(art_liblog, kWrite);
  void* bound = ::dlsym(RTLD_DEFAULT, kWrite);
  ::dlclose(art_liblog);
  if (own == nullptr || bound == nullptr || own == bound) {
    return;
  }
  jclass cls = env->FindClass("android/util/Log");
  if (cls == nullptr) {
    env->ExceptionClear();
    return;
  }
  const JNINativeMethod method = {
      const_cast<char*>("println_native"),
      const_cast<char*>("(IILjava/lang/String;Ljava/lang/String;)I"),
      reinterpret_cast<void*>(&Log_println_native)};
  if (env->RegisterNatives(cls, &method, 1) != JNI_OK) {
    env->ExceptionClear();
    log::write(log::Level::Warn, "acl.runtime.jvm",
               "android.util.Log writes through " + library_of(bound) +
                   ", not ART's liblog, and could not be given a4l's log");
  } else {
    log::write(log::Level::Info, "acl.runtime.jvm",
               "android.util.Log -> a4l's log: liblog's write is " +
                   library_of(bound) + "'s here, not ART's");
  }
  env->DeleteLocalRef(cls);
}

void register_framework_natives(JNIEnv* env) {
  if (env == nullptr)
    return;

  // The framework's SystemClock declares these four @CriticalNative, and
  // the functions below take a JNIEnv* and a class. They are left so on
  // purpose: none has a declared argument, so there is nothing to misread
  // whichever way it is called, and the JVM backend's shim class calls the
  // same functions the ordinary way. tools/audit-native-abi.py lists them
  // as benign.
  if (jclass cls = env->FindClass("android/os/SystemClock"); cls != nullptr) {
    const std::array<JNINativeMethod, 4> methods{{
        {const_cast<char*>("uptimeMillis"), const_cast<char*>("()J"),
         reinterpret_cast<void*>(&SystemClock_uptimeMillis)},
        {const_cast<char*>("elapsedRealtime"), const_cast<char*>("()J"),
         reinterpret_cast<void*>(&SystemClock_elapsedRealtime)},
        {const_cast<char*>("elapsedRealtimeNanos"), const_cast<char*>("()J"),
         reinterpret_cast<void*>(&SystemClock_elapsedRealtimeNanos)},
        {const_cast<char*>("currentThreadTimeMillis"), const_cast<char*>("()J"),
         reinterpret_cast<void*>(&SystemClock_currentThreadTimeMillis)},
    }};
    if (env->RegisterNatives(cls, methods.data(),
                             static_cast<jint>(methods.size())) != JNI_OK) {
      env->ExceptionClear();
      log::write(log::Level::Warn, "acl.runtime.jvm",
                 "RegisterNatives(android.os.SystemClock) failed");
    } else {
      log::write(log::Level::Info, "acl.runtime.jvm",
                 "framework native bound: android.os.SystemClock");
    }
    env->DeleteLocalRef(cls);
  } else {
    env->ExceptionClear();
  }

  // android.util.Log — the first vendored framework class with an a4l native.
  if (jclass log_cls = env->FindClass("android/util/Log"); log_cls != nullptr) {
    const std::array<JNINativeMethod, 1> methods{{
        {const_cast<char*>("write0"),
         const_cast<char*>("(ILjava/lang/String;Ljava/lang/String;)I"),
         reinterpret_cast<void*>(&Log_write0)},
    }};
    if (env->RegisterNatives(log_cls, methods.data(),
                             static_cast<jint>(methods.size())) != JNI_OK) {
      env->ExceptionClear();
      log::write(log::Level::Warn, "acl.runtime.jvm",
                 "RegisterNatives(android.util.Log) failed");
    } else {
      log::write(log::Level::Info, "acl.runtime.jvm",
                 "framework native bound: android.util.Log");
    }
    env->DeleteLocalRef(log_cls);
  } else {
    env->ExceptionClear();  // no framework on the boot classpath -> nothing to
                            // bind
  }

  // android.media.AudioTrack -> acl::audio (PipeWire / counting sink).
  if (jclass at_cls = env->FindClass("android/media/AudioTrack");
      at_cls != nullptr) {
    const std::array<JNINativeMethod, 5> methods{{
        {const_cast<char*>("nativeOpen"), const_cast<char*>("(II)J"),
         reinterpret_cast<void*>(&AudioTrack_nativeOpen)},
        {const_cast<char*>("nativeWrite"), const_cast<char*>("(J[SII)I"),
         reinterpret_cast<void*>(&AudioTrack_nativeWrite)},
        {const_cast<char*>("nativeStart"), const_cast<char*>("(J)V"),
         reinterpret_cast<void*>(&AudioTrack_nativeStart)},
        {const_cast<char*>("nativeStop"), const_cast<char*>("(J)V"),
         reinterpret_cast<void*>(&AudioTrack_nativeStop)},
        {const_cast<char*>("nativeRelease"), const_cast<char*>("(J)V"),
         reinterpret_cast<void*>(&AudioTrack_nativeRelease)},
    }};
    if (env->RegisterNatives(at_cls, methods.data(),
                             static_cast<jint>(methods.size())) != JNI_OK) {
      env->ExceptionClear();
      log::write(log::Level::Warn, "acl.runtime.jvm",
                 "RegisterNatives(android.media.AudioTrack) failed");
    } else {
      log::write(log::Level::Info, "acl.runtime.jvm",
                 "framework native bound: android.media.AudioTrack");
    }
    env->DeleteLocalRef(at_cls);
  } else {
    env->ExceptionClear();
  }

  // android.media.AudioManager -> acl::svc::AudioService (the svc/ hub
  // boundary).
  if (jclass am_cls = env->FindClass("android/media/AudioManager");
      am_cls != nullptr) {
    const std::array<JNINativeMethod, 4> methods{{
        {const_cast<char*>("nativeGetStreamVolume"), const_cast<char*>("(I)I"),
         reinterpret_cast<void*>(&AudioManager_getStreamVolume)},
        {const_cast<char*>("nativeSetStreamVolume"), const_cast<char*>("(II)V"),
         reinterpret_cast<void*>(&AudioManager_setStreamVolume)},
        {const_cast<char*>("nativeGetStreamMaxVolume"),
         const_cast<char*>("(I)I"),
         reinterpret_cast<void*>(&AudioManager_getStreamMaxVolume)},
        {const_cast<char*>("nativeIsMusicActive"), const_cast<char*>("()Z"),
         reinterpret_cast<void*>(&AudioManager_isMusicActive)},
    }};
    if (env->RegisterNatives(am_cls, methods.data(),
                             static_cast<jint>(methods.size())) != JNI_OK) {
      env->ExceptionClear();
      log::write(log::Level::Warn, "acl.runtime.jvm",
                 "RegisterNatives(android.media.AudioManager) failed");
    } else {
      log::write(log::Level::Info, "acl.runtime.jvm",
                 "framework native bound: android.media.AudioManager");
    }
    env->DeleteLocalRef(am_cls);
  } else {
    env->ExceptionClear();
  }

  // android.content.SharedPreferences (getters) + .Editor (putters) -> svc/
  // prefs.
  if (jclass sp_cls = env->FindClass("android/content/SharedPreferences");
      sp_cls != nullptr) {
    const std::array<JNINativeMethod, 2> methods{{
        {const_cast<char*>("nativeGetString"),
         const_cast<char*>(
             "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;"),
         reinterpret_cast<void*>(&Prefs_nativeGetString)},
        {const_cast<char*>("nativeGetInt"),
         const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;I)I"),
         reinterpret_cast<void*>(&Prefs_nativeGetInt)},
    }};
    if (env->RegisterNatives(sp_cls, methods.data(), 2) != JNI_OK)
      env->ExceptionClear();
    env->DeleteLocalRef(sp_cls);
  } else {
    env->ExceptionClear();
  }
  if (jclass ed_cls =
          env->FindClass("android/content/SharedPreferences$Editor");
      ed_cls != nullptr) {
    const std::array<JNINativeMethod, 2> methods{{
        {const_cast<char*>("nativePutString"),
         const_cast<char*>(
             "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V"),
         reinterpret_cast<void*>(&Prefs_nativePutString)},
        {const_cast<char*>("nativePutInt"),
         const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;I)V"),
         reinterpret_cast<void*>(&Prefs_nativePutInt)},
    }};
    if (env->RegisterNatives(ed_cls, methods.data(), 2) != JNI_OK)
      env->ExceptionClear();
    env->DeleteLocalRef(ed_cls);
    log::write(log::Level::Info, "acl.runtime.jvm",
               "framework native bound: android.content.SharedPreferences");
  } else {
    env->ExceptionClear();
  }

  // More svc/ Managers (ActivityManager, WindowManager.Display,
  // MediaSessionManager).
  const JNINativeMethod am_m[] = {
      {const_cast<char*>("nativeGetMemoryClass"), const_cast<char*>("()I"),
       reinterpret_cast<void*>(&ActivityManager_getMemoryClass)},
      {const_cast<char*>("nativeIsLowRamDevice"), const_cast<char*>("()Z"),
       reinterpret_cast<void*>(&ActivityManager_isLowRamDevice)},
  };
  bind(env, "android/app/ActivityManager", am_m, 2);
  const JNINativeMethod disp_m[] = {
      {const_cast<char*>("nativeGetWidth"), const_cast<char*>("()I"),
       reinterpret_cast<void*>(&Display_getWidth)},
      {const_cast<char*>("nativeGetHeight"), const_cast<char*>("()I"),
       reinterpret_cast<void*>(&Display_getHeight)},
      {const_cast<char*>("nativeGetRotation"), const_cast<char*>("()I"),
       reinterpret_cast<void*>(&Display_getRotation)},
  };
  bind(env, "android/view/Display", disp_m, 3);
  const JNINativeMethod msm_m[] = {
      {const_cast<char*>("nativeActiveSessionCount"), const_cast<char*>("()I"),
       reinterpret_cast<void*>(&MediaSessionManager_activeCount)},
  };
  bind(env, "android/media/session/MediaSessionManager", msm_m, 1);
  register_acl_supplemental_natives(env);
  const JNINativeMethod ms_m[] = {
      {const_cast<char*>("nativeRegister"), const_cast<char*>("()V"),
       reinterpret_cast<void*>(&MediaSession_register)},
  };
  if (bind(env, "android/media/session/MediaSession", ms_m, 1)) {
    log::write(log::Level::Info, "acl.runtime.jvm",
               "framework natives bound: ActivityManager, Display, "
               "MediaSession(Manager)");
  }

  // android.graphics.Bitmap / Canvas -> gfx/ rasterizer.
  const JNINativeMethod bmp_m[] = {
      {const_cast<char*>("nativeCreate"), const_cast<char*>("(II)J"),
       reinterpret_cast<void*>(&Bitmap_nativeCreate)},
      {const_cast<char*>("nativeGetPixel"), const_cast<char*>("(JII)I"),
       reinterpret_cast<void*>(&Bitmap_nativeGetPixel)},
      {const_cast<char*>("nativeDescribe"), const_cast<char*>("(J)V"),
       reinterpret_cast<void*>(&Bitmap_nativeDescribe)},
  };
  bind(env, "android/graphics/Bitmap", bmp_m, 3);
  const JNINativeMethod canvas_m[] = {
      {const_cast<char*>("nativeDrawColor"), const_cast<char*>("(JI)V"),
       reinterpret_cast<void*>(&Canvas_nativeDrawColor)},
      {const_cast<char*>("nativeDrawRect"), const_cast<char*>("(JFFFFI)V"),
       reinterpret_cast<void*>(&Canvas_nativeDrawRect)},
  };
  if (bind(env, "android/graphics/Canvas", canvas_m, 2)) {
    log::write(
        log::Level::Info, "acl.runtime.jvm",
        "framework natives bound: android.graphics.Canvas/Bitmap -> gfx");
  }
}

}  // namespace acl::runtime
