// SPDX-License-Identifier: Apache-2.0
// Provenance: android.hardware.Camera's native contract from AOSP
// frameworks/base/core/java/android/hardware/Camera.java (native names and
// signatures, CameraInfo's fields) and the SDK documentation for
// Camera.getCameraInfo. No GPL-3.0 sources.

#include "svc/camera/camera_jni.h"

// JNINativeMethod.{name,signature} are char* (not const); the literal method
// table is read-only.
#pragma GCC diagnostic ignored "-Wwrite-strings"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "log/log.h"
#include "svc/camera/camera.h"

namespace acl::svc::camera {
namespace {

constexpr const char* kTag = "acl.svc.camera.jni";
// Set once, before the app runs.
std::function<bool()> g_allowed;
FeedFor g_on_surface;
FeedFor g_on_texture;
ReaderFor g_on_reader;
jmethodID g_on_frame = nullptr;  // CameraDeviceUser.onFrame
JavaVM* g_vm = nullptr;
jclass g_camera = nullptr;
jmethodID g_post = nullptr;  // Camera.postEventFromNative
jclass g_photo = nullptr;
jmethodID g_jpeg = nullptr;  // CameraPhoto.jpeg
jclass g_brightness = nullptr;
jmethodID g_previewing = nullptr;  // ScreenBrightness.previewing
std::atomic<int> g_previews{0};

// A preview started (1) or stopped (-1): the screen is made bright enough to
// see it by.
void count_preview(JNIEnv* env, int change) {
  const int now = g_previews += change;
  if (g_previewing != nullptr && (now == 0 || (now == 1 && change > 0)))
    env->CallStaticVoidMethod(g_brightness, g_previewing,
                              now > 0 ? JNI_TRUE : JNI_FALSE);
}

// Camera's CAMERA_MSG_ values.
constexpr jint kMsgError = 0x001;
constexpr jint kMsgShutter = 0x002;
constexpr jint kMsgFocus = 0x004;
constexpr jint kMsgPreviewFrame = 0x010;
constexpr jint kMsgRaw = 0x080;
constexpr jint kMsgJpeg = 0x100;
constexpr jint kMsgFocusMove = 0x800;

// The preview's thread, in Java.
thread_local JNIEnv* t_env = nullptr;

void thread_begin() {
  JavaVMAttachArgs args{JNI_VERSION_1_6, const_cast<char*>("a4l-camera"),
                        nullptr};
  if (g_vm->AttachCurrentThreadAsDaemon(reinterpret_cast<void**>(&t_env),
                                        &args) != JNI_OK)
    t_env = nullptr;
}

void thread_end() {
  if (t_env != nullptr)
    g_vm->DetachCurrentThread();
  t_env = nullptr;
}

// CAMERA_MSG_FOCUS or CAMERA_MSG_FOCUS_MOVE, on the preview's thread.
void post_focus(jobject weak_this, jint msg, bool yes) {
  if (JNIEnv* env = t_env; env != nullptr && g_post != nullptr)
    env->CallStaticVoidMethod(g_camera, g_post, weak_this, msg, yes ? 1 : 0, 0,
                              nullptr);
}

// What the app's PreviewCallback is given, and when: one frame each time it is
// asked for (Camera asks again after each, unless the callback was a one-shot
// one), or one for each buffer the app has added.
struct Callback {
  jobject weak_this = nullptr;  // the Camera's WeakReference, a global ref
  std::mutex mu;
  bool once = false;               // guarded by mu
  bool with_buffers = false;       // guarded by mu
  std::deque<jbyteArray> buffers;  // global refs; guarded by mu

  bool wants() {
    std::lock_guard<std::mutex> lk(mu);
    return t_env != nullptr && (once || (with_buffers && !buffers.empty()));
  }

  void give(const std::vector<std::uint8_t>& bytes) {
    JNIEnv* env = t_env;
    const auto size = static_cast<jsize>(bytes.size());
    jbyteArray array = nullptr;
    {
      std::lock_guard<std::mutex> lk(mu);
      if (once) {
        once = false;
      } else if (with_buffers && !buffers.empty()) {
        jbyteArray global = buffers.front();
        buffers.pop_front();
        array = static_cast<jbyteArray>(env->NewLocalRef(global));
        env->DeleteGlobalRef(global);
      } else {
        return;  // taken back meanwhile
      }
    }
    if (array == nullptr) {
      array = env->NewByteArray(size);
    } else if (env->GetArrayLength(array) < size) {
      log::w(kTag, "preview: a callback buffer of {} bytes is too small for {}",
             env->GetArrayLength(array), size);
      env->DeleteLocalRef(array);
      return;
    }
    if (array != nullptr) {
      env->SetByteArrayRegion(array, 0, size,
                              reinterpret_cast<const jbyte*>(bytes.data()));
      env->CallStaticVoidMethod(g_camera, g_post, weak_this, kMsgPreviewFrame,
                                0, 0, array);
      env->DeleteLocalRef(array);
    }
    if (env->ExceptionCheck() == JNI_TRUE) {
      env->ExceptionDescribe();
      env->ExceptionClear();
    }
  }

  void drop_buffers(JNIEnv* env) {
    for (jbyteArray b : buffers)
      env->DeleteGlobalRef(b);
    buffers.clear();
  }
};

// What Camera.mNativeContext holds.
struct Open {
  std::unique_ptr<Session> session;
  Callback callback;
  std::atomic<bool> focus_moves{false};  // enableFocusMoveCallback
  jobject watcher = nullptr;  // the CameraDeviceUser, a global ref, or null
  ReaderFeed read;            // its YUV_420_888 images
};

// CameraService.nDescribe.
jstring describeCamera(JNIEnv* env, jclass, jint id) {
  const std::string d = describe(id);
  return d.empty() ? nullptr : env->NewStringUTF(d.c_str());
}

jint getNumberOfCameras(JNIEnv*, jclass) {
  return static_cast<jint>(cameras().size());
}

// CameraInfo for camera `id`. An id out of range is a RuntimeException, as
// getCameraInfo documents. overrideToPortrait turns a landscape camera's
// image for an app that only runs upright; a4l has no such apps to tell
// apart, and leaves the orientation as the camera reports it.
void getCameraInfo(JNIEnv* env,
                   jclass,
                   jint id,
                   jboolean override_to_portrait,
                   jobject info) {
  (void)override_to_portrait;
  const auto& list = cameras();
  if (id < 0 || static_cast<std::size_t>(id) >= list.size()) {
    if (jclass e = env->FindClass("java/lang/RuntimeException"))
      env->ThrowNew(e, "Unknown camera ID");
    return;
  }
  if (info == nullptr) {
    if (jclass e = env->FindClass("java/lang/NullPointerException"))
      env->ThrowNew(e, "CameraInfo is null");
    return;
  }
  const CameraDesc& d = list[static_cast<std::size_t>(id)];
  jclass cls = env->GetObjectClass(info);
  if (jfieldID f = env->GetFieldID(cls, "facing", "I"))
    env->SetIntField(info, f, d.facing);
  if (jfieldID f = env->GetFieldID(cls, "orientation", "I"))
    env->SetIntField(info, f, d.orientation);
  // No shutter sound is forced on a host.
  if (jfieldID f = env->GetFieldID(cls, "canDisableShutterSound", "Z"))
    env->SetBooleanField(info, f, JNI_TRUE);
  env->DeleteLocalRef(cls);
  env->ExceptionClear();  // a field a framework of another version lacks
}

void throw_runtime(JNIEnv* env, const char* what) {
  if (jclass e = env->FindClass("java/lang/RuntimeException"))
    env->ThrowNew(e, what);
}

// The Camera's own Open, kept in its mNativeContext as Android's native side
// keeps its context there.
jfieldID context_field(JNIEnv* env, jobject self) {
  static jfieldID f = nullptr;
  if (f == nullptr) {
    jclass cls = env->GetObjectClass(self);
    f = env->GetFieldID(cls, "mNativeContext", "J");
    env->DeleteLocalRef(cls);
  }
  return f;
}

// The camera `self` has open; nullptr, with the exception Android throws, once
// it has been released.
Open* opened(JNIEnv* env, jobject self) {
  jfieldID f = context_field(env, self);
  auto* o = f != nullptr ? reinterpret_cast<Open*>(env->GetLongField(self, f))
                         : nullptr;
  if (o == nullptr)
    throw_runtime(env,
                  "Camera is being used after Camera.release() was called");
  return o;
}

// Camera.open: the camera is held for this Camera until native_release. 0,
// or -EACCES / -ENODEV / -EBUSY, which Camera.open turns into a
// RuntimeException.
jint nativeSetup(JNIEnv* env,
                 jobject self,
                 jobject weak_this,
                 jint id,
                 jstring package,
                 jboolean override_to_portrait,
                 jboolean force_slow_jpeg) {
  (void)package, (void)override_to_portrait, (void)force_slow_jpeg;
  jfieldID f = context_field(env, self);
  if (f == nullptr)
    return -19;  // -ENODEV
  // Checked here too: an app need not ask before it opens one.
  if (!g_allowed || !g_allowed())
    return -13;  // -EACCES
  int error = 0;
  std::unique_ptr<Session> s = Session::open(id, &error);
  if (!s)
    return error;
  auto* o = new Open();
  o->session = std::move(s);
  o->callback.weak_this = env->NewGlobalRef(weak_this);
  o->session->on_focus(
      [o](bool yes) { post_focus(o->callback.weak_this, kMsgFocus, yes); },
      [o](bool yes) {
        if (o->focus_moves)
          post_focus(o->callback.weak_this, kMsgFocusMove, yes);
      });
  env->SetLongField(self, f, reinterpret_cast<jlong>(o));
  return 0;
}

void nativeRelease(JNIEnv* env, jobject self) {
  jfieldID f = context_field(env, self);
  if (f == nullptr)
    return;
  auto* o = reinterpret_cast<Open*>(env->GetLongField(self, f));
  if (o == nullptr)
    return;
  env->SetLongField(self, f, 0);
  if (o->session->previewing())
    count_preview(env, -1);
  o->session.reset();  // no callback runs after this
  o->callback.drop_buffers(env);
  env->DeleteGlobalRef(o->callback.weak_this);
  if (o->watcher != nullptr)
    env->DeleteGlobalRef(o->watcher);
  delete o;
}

jstring nativeGetParameters(JNIEnv* env, jobject self) {
  Open* o = opened(env, self);
  return o != nullptr ? env->NewStringUTF(o->session->parameters().c_str())
                      : nullptr;
}

void nativeSetParameters(JNIEnv* env, jobject self, jstring params) {
  Open* o = opened(env, self);
  if (o == nullptr || params == nullptr)
    return;
  const char* utf = env->GetStringUTFChars(params, nullptr);
  const bool ok = utf != nullptr && o->session->set_parameters(utf);
  if (utf != nullptr)
    env->ReleaseStringUTFChars(params, utf);
  if (!ok)
    throw_runtime(env, "setParameters failed");
}

// What an open camera is asked that needs nothing behind it: the lock a
// MediaRecorder takes, the shutter sound. Each is
// taken and kept by Java, or has no effect here.
void noop(JNIEnv*, jobject) {}
void noopObject(JNIEnv*, jobject, jobject) {}
jboolean shutterSound(JNIEnv*, jobject, jboolean) {
  return JNI_TRUE;
}

void autoFocus(JNIEnv* env, jobject self) {
  Open* o = opened(env, self);
  if (o == nullptr || g_post == nullptr)
    return;
  if (const auto now = o->session->autofocus())
    env->CallStaticVoidMethod(g_camera, g_post, o->callback.weak_this,
                              kMsgFocus, *now ? 1 : 0, 0, nullptr);
}

void cancelAutoFocus(JNIEnv* env, jobject self) {
  if (Open* o = opened(env, self))
    o->session->cancel_autofocus();
}

void focusMoveCallback(JNIEnv* env, jobject self, jint on) {
  if (Open* o = opened(env, self))
    o->focus_moves = on != 0;
}

void setDisplayOrientation(JNIEnv* env, jobject self, jint degrees) {
  if (degrees != 0 && degrees != 90 && degrees != 180 && degrees != 270) {
    if (jclass e = env->FindClass("java/lang/IllegalArgumentException"))
      env->ThrowNew(e, "setDisplayOrientation: 0, 90, 180 or 270");
    return;
  }
  if (Open* o = opened(env, self))
    o->session->set_display_orientation(degrees);
}

void setPreviewSurface(JNIEnv* env, jobject self, jobject surface) {
  if (Open* o = opened(env, self))
    o->session->show_on(surface != nullptr && g_on_surface
                            ? g_on_surface(env, surface)
                            : Feed());
}

void setPreviewTexture(JNIEnv* env, jobject self, jobject texture) {
  if (Open* o = opened(env, self))
    o->session->show_on(texture != nullptr && g_on_texture
                            ? g_on_texture(env, texture)
                            : Feed());
}

void setHasPreviewCallback(JNIEnv* env,
                           jobject self,
                           jboolean installed,
                           jboolean manual) {
  Open* o = opened(env, self);
  if (o == nullptr)
    return;
  Callback& c = o->callback;
  std::lock_guard<std::mutex> lk(c.mu);
  c.once = installed == JNI_TRUE && manual != JNI_TRUE;
  c.with_buffers = installed == JNI_TRUE && manual == JNI_TRUE;
  if (!c.with_buffers)
    c.drop_buffers(env);
}

void addCallbackBuffer(JNIEnv* env, jobject self, jbyteArray buffer, jint msg) {
  Open* o = opened(env, self);
  if (o == nullptr || buffer == nullptr || msg != kMsgPreviewFrame)
    return;
  auto global = static_cast<jbyteArray>(env->NewGlobalRef(buffer));
  std::lock_guard<std::mutex> lk(o->callback.mu);
  o->callback.buffers.push_back(global);
}

jboolean previewEnabled(JNIEnv* env, jobject self) {
  Open* o = opened(env, self);
  return o != nullptr && o->session->previewing() ? JNI_TRUE : JNI_FALSE;
}

void startPreview(JNIEnv* env, jobject self) {
  Open* o = opened(env, self);
  if (o == nullptr)
    return;
  PreviewClient client;
  client.thread_begin = thread_begin;
  client.thread_end = thread_end;
  if (g_post != nullptr) {
    client.wants_bytes = [o] { return o->callback.wants(); };
    client.bytes = [o](const std::vector<std::uint8_t>& b) {
      o->callback.give(b);
    };
  }
  if (o->watcher != nullptr) {
    client.frame = [o](std::int64_t ts) {
      JNIEnv* e = t_env;
      if (e == nullptr)
        return false;
      const bool wanted =
          e->CallBooleanMethod(o->watcher, g_on_frame, ts) == JNI_TRUE;
      if (e->ExceptionCheck() == JNI_TRUE) {
        e->ExceptionDescribe();
        e->ExceptionClear();
        return false;
      }
      return wanted;
    };
    client.picture = o->read;
  }
  const bool was = o->session->previewing();
  if (!o->session->start_preview(std::move(client)))
    throw_runtime(env, "startPreview failed");
  else if (!was)
    count_preview(env, 1);
}

int number(const std::map<std::string, std::string>& p,
           const char* key,
           int otherwise) {
  const auto it = p.find(key);
  return it != p.end() ? std::atoi(it->second.c_str()) : otherwise;
}

// The photo's picture, or none, on the camera's thread: what of `msgs` the
// app has a callback for is sent, or an error.
void photo_taken(jobject weak_this,
                 int msgs,
                 int quality,
                 int degrees,
                 const Picture* pic,
                 int matrix,
                 bool full_range) {
  JNIEnv* env = t_env;
  if (env == nullptr)
    return;
  const auto post = [&](int msg, int arg, jobject data) {
    env->CallStaticVoidMethod(g_camera, g_post, weak_this, msg, arg, 0, data);
  };
  jobject jpeg = nullptr;
  if (pic != nullptr) {
    if ((msgs & kMsgShutter) != 0)
      post(kMsgShutter, 0, nullptr);
    // No camera here gives its raw data; Android sends null then.
    if ((msgs & kMsgRaw) != 0)
      post(kMsgRaw, 0, nullptr);
    if ((msgs & kMsgJpeg) == 0)
      return;
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::duration t) {
      return std::chrono::duration_cast<std::chrono::milliseconds>(t).count();
    };
    const Clock::time_point start = Clock::now();
    std::vector<std::uint8_t> rgba;
    to_rgba(*pic, matrix, full_range, &rgba);
    const Clock::time_point converted = Clock::now();
    jobject pixels =
        env->NewDirectByteBuffer(rgba.data(), static_cast<jlong>(rgba.size()));
    if (pixels != nullptr)
      jpeg = env->CallStaticObjectMethod(
          g_photo, g_jpeg, pixels, static_cast<jint>(pic->width),
          static_cast<jint>(pic->height), quality, degrees);
    if (env->ExceptionCheck() == JNI_TRUE) {
      env->ExceptionDescribe();
      env->ExceptionClear();
      jpeg = nullptr;
    }
    env->DeleteLocalRef(pixels);
    log::i(kTag, "photo: {}x{}, converted in {} ms, encoded in {} ms",
           pic->width, pic->height, ms(converted - start),
           ms(Clock::now() - converted));
  }
  if (jpeg != nullptr) {
    post(kMsgJpeg, 0, jpeg);
    env->DeleteLocalRef(jpeg);
  } else {
    log::w(kTag, "takePicture: {}",
           pic != nullptr ? "the picture was not encoded"
                          : "the camera gave no picture");
    post(kMsgError, 1, nullptr);  // CAMERA_ERROR_UNKNOWN
  }
}

void takePicture(JNIEnv* env, jobject self, jint msgs) {
  Open* o = opened(env, self);
  if (o == nullptr)
    return;
  if (!o->session->previewing() || g_post == nullptr || g_jpeg == nullptr) {
    throw_runtime(env, "takePicture failed");  // as without a preview
    return;
  }
  const auto params = unflatten(o->session->parameters());
  int quality = number(params, "jpeg-quality", 90);
  quality = quality < 1 || quality > 100 ? 90 : quality;
  const int degrees = number(params, "rotation", 0);
  PreviewClient client;
  client.thread_begin = thread_begin;
  client.thread_end = thread_end;
  client.still = [weak = o->callback.weak_this, msgs, quality, degrees](
                     const Picture* pic, int matrix, bool full_range) {
    photo_taken(weak, msgs, quality, degrees, pic, matrix, full_range);
  };
  const bool ok = o->session->take_picture(std::move(client));
  count_preview(env, -1);  // it is stopped either way
  if (!ok)
    throw_runtime(env, "takePicture failed");
}

// CameraDeviceUser.nWatch, with the preview stopped: a preview's thread uses
// what this sets.
void watchFrames(JNIEnv* env,
                 jclass,
                 jobject camera,
                 jobject to,
                 jobject reader) {
  Open* o = opened(env, camera);
  if (o == nullptr || g_on_frame == nullptr)
    return;
  if (o->session->previewing()) {
    throw_runtime(env, "nWatch while the preview runs");
    return;
  }
  if (o->watcher != nullptr)
    env->DeleteGlobalRef(o->watcher);
  o->watcher = env->NewGlobalRef(to);
  o->read = reader != nullptr && g_on_reader ? g_on_reader(env, reader)
                                             : ReaderFeed();
}

void stopPreview(JNIEnv* env, jobject self) {
  Open* o = opened(env, self);
  if (o == nullptr || !o->session->previewing())
    return;
  o->session->stop_preview();
  count_preview(env, -1);
}

}  // namespace

void register_camera_natives(JNIEnv* env,
                             std::function<bool()> allowed,
                             FeedFor on_surface,
                             FeedFor on_texture,
                             ReaderFor on_reader) {
  g_allowed = std::move(allowed);
  g_on_surface = std::move(on_surface);
  g_on_texture = std::move(on_texture);
  g_on_reader = std::move(on_reader);
  jclass cls = env->FindClass("android/hardware/Camera");
  if (cls == nullptr) {
    env->ExceptionClear();
    return;
  }
  env->GetJavaVM(&g_vm);
  g_camera = static_cast<jclass>(env->NewGlobalRef(cls));
  g_post = env->GetStaticMethodID(cls, "postEventFromNative",
                                  "(Ljava/lang/Object;IIILjava/lang/Object;)V");
  if (g_post == nullptr)
    env->ExceptionClear();
  if (jclass p = env->FindClass("org/acl/internal/CameraPhoto")) {
    g_photo = static_cast<jclass>(env->NewGlobalRef(p));
    g_jpeg = env->GetStaticMethodID(p, "jpeg", "(Ljava/nio/ByteBuffer;IIII)[B");
    env->DeleteLocalRef(p);
  }
  env->ExceptionClear();  // a host jar without it
  if (jclass c = env->FindClass("org/acl/internal/CameraService")) {
    const JNINativeMethod m = {const_cast<char*>("nDescribe"),
                               const_cast<char*>("(I)Ljava/lang/String;"),
                               reinterpret_cast<void*>(describeCamera)};
    env->RegisterNatives(c, &m, 1);
    env->DeleteLocalRef(c);
  }
  env->ExceptionClear();
  if (jclass c = env->FindClass("org/acl/internal/CameraDeviceUser")) {
    const JNINativeMethod m = {
        const_cast<char*>("nWatch"),
        const_cast<char*>("(Landroid/hardware/Camera;Lorg/acl/internal/"
                          "CameraDeviceUser;Landroid/view/Surface;)V"),
        reinterpret_cast<void*>(watchFrames)};
    env->RegisterNatives(c, &m, 1);
    g_on_frame = env->GetMethodID(c, "onFrame", "(J)Z");
    env->DeleteLocalRef(c);
  }
  env->ExceptionClear();
  if (jclass b = env->FindClass("org/acl/internal/ScreenBrightness")) {
    g_brightness = static_cast<jclass>(env->NewGlobalRef(b));
    g_previewing = env->GetStaticMethodID(b, "previewing", "(Z)V");
    env->DeleteLocalRef(b);
  }
  env->ExceptionClear();  // a host jar without it
  const JNINativeMethod methods[] = {
      {"getNumberOfCameras", "()I",
       reinterpret_cast<void*>(getNumberOfCameras)},
      {"_getCameraInfo", "(IZLandroid/hardware/Camera$CameraInfo;)V",
       reinterpret_cast<void*>(getCameraInfo)},
      {"native_setup", "(Ljava/lang/Object;ILjava/lang/String;ZZ)I",
       reinterpret_cast<void*>(nativeSetup)},
      {"native_release", "()V", reinterpret_cast<void*>(nativeRelease)},
      {"native_getParameters", "()Ljava/lang/String;",
       reinterpret_cast<void*>(nativeGetParameters)},
      {"native_setParameters", "(Ljava/lang/String;)V",
       reinterpret_cast<void*>(nativeSetParameters)},
      {"lock", "()V", reinterpret_cast<void*>(noop)},
      {"unlock", "()V", reinterpret_cast<void*>(noop)},
      {"reconnect", "()V", reinterpret_cast<void*>(noop)},
      {"setDisplayOrientation", "(I)V",
       reinterpret_cast<void*>(setDisplayOrientation)},
      {"_enableShutterSound", "(Z)Z", reinterpret_cast<void*>(shutterSound)},
      {"setHasPreviewCallback", "(ZZ)V",
       reinterpret_cast<void*>(setHasPreviewCallback)},
      {"_addCallbackBuffer", "([BI)V",
       reinterpret_cast<void*>(addCallbackBuffer)},
      {"setPreviewTexture", "(Landroid/graphics/SurfaceTexture;)V",
       reinterpret_cast<void*>(setPreviewTexture)},
      {"setPreviewSurface", "(Landroid/view/Surface;)V",
       reinterpret_cast<void*>(setPreviewSurface)},
      {"setPreviewCallbackSurface", "(Landroid/view/Surface;)V",
       reinterpret_cast<void*>(noopObject)},
      {"previewEnabled", "()Z", reinterpret_cast<void*>(previewEnabled)},
      {"startPreview", "()V", reinterpret_cast<void*>(startPreview)},
      {"native_takePicture", "(I)V", reinterpret_cast<void*>(takePicture)},
      {"_stopPreview", "()V", reinterpret_cast<void*>(stopPreview)},
      {"native_autoFocus", "()V", reinterpret_cast<void*>(autoFocus)},
      {"enableFocusMoveCallback", "(I)V",
       reinterpret_cast<void*>(focusMoveCallback)},
      {"native_cancelAutoFocus", "()V",
       reinterpret_cast<void*>(cancelAutoFocus)},
  };
  int bound = 0;
  for (const JNINativeMethod& m : methods) {
    JNINativeMethod nm = m;
    if (env->RegisterNatives(cls, &nm, 1) == JNI_OK)
      ++bound;
    else
      env->ExceptionClear();
  }
  env->DeleteLocalRef(cls);
  log::i(kTag, "android.hardware.Camera natives registered ({} of {})", bound,
         sizeof methods / sizeof methods[0]);
}

}  // namespace acl::svc::camera
