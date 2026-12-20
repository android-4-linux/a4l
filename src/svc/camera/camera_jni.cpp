// SPDX-License-Identifier: Apache-2.0
// Provenance: android.hardware.Camera's native contract from AOSP
// frameworks/base/core/java/android/hardware/Camera.java (native names and
// signatures, CameraInfo's fields) and the SDK documentation for
// Camera.getCameraInfo. No GPL-3.0 sources.

#include "svc/camera/camera_jni.h"

// JNINativeMethod.{name,signature} are char* (not const); the literal method
// table is read-only.
#pragma GCC diagnostic ignored "-Wwrite-strings"

#include <cstddef>
#include <memory>
#include <string>
#include <utility>

#include "log/log.h"
#include "svc/camera/camera.h"

namespace acl::svc::camera {
namespace {

constexpr const char* kTag = "acl.svc.camera.jni";
std::function<bool()> g_allowed;  // set once, before the app runs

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

// The Camera's own Session, kept in its mNativeContext as Android's native
// side keeps its context there.
jfieldID context_field(JNIEnv* env, jobject self) {
  static jfieldID f = nullptr;
  if (f == nullptr) {
    jclass cls = env->GetObjectClass(self);
    f = env->GetFieldID(cls, "mNativeContext", "J");
    env->DeleteLocalRef(cls);
  }
  return f;
}

Session* session(JNIEnv* env, jobject self) {
  jfieldID f = context_field(env, self);
  return f ? reinterpret_cast<Session*>(env->GetLongField(self, f)) : nullptr;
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
  (void)weak_this, (void)package, (void)override_to_portrait,
      (void)force_slow_jpeg;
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
  env->SetLongField(self, f, reinterpret_cast<jlong>(s.release()));
  return 0;
}

void nativeRelease(JNIEnv* env, jobject self) {
  jfieldID f = context_field(env, self);
  if (f == nullptr)
    return;
  delete reinterpret_cast<Session*>(env->GetLongField(self, f));
  env->SetLongField(self, f, 0);
}

jstring nativeGetParameters(JNIEnv* env, jobject self) {
  Session* s = session(env, self);
  if (s == nullptr) {
    throw_runtime(env,
                  "Camera is being used after Camera.release() was called");
    return nullptr;
  }
  return env->NewStringUTF(s->parameters().c_str());
}

void nativeSetParameters(JNIEnv* env, jobject self, jstring params) {
  Session* s = session(env, self);
  if (s == nullptr || params == nullptr) {
    throw_runtime(env,
                  "Camera is being used after Camera.release() was called");
    return;
  }
  const char* utf = env->GetStringUTFChars(params, nullptr);
  const bool ok = utf != nullptr && s->set_parameters(utf);
  if (utf != nullptr)
    env->ReleaseStringUTFChars(params, utf);
  if (!ok)
    throw_runtime(env, "setParameters failed");
}

// What an open camera is asked that needs nothing behind it yet: the lock a
// MediaRecorder takes, the display's rotation, the shutter sound, the
// callbacks wanted. Each is taken and kept by Java, or has no effect here.
void noop(JNIEnv*, jobject) {}
void noopInt(JNIEnv*, jobject, jint) {}
void noopBools(JNIEnv*, jobject, jboolean, jboolean) {}
void noopObject(JNIEnv*, jobject, jobject) {}
void noopBuffer(JNIEnv*, jobject, jbyteArray, jint) {}
jboolean shutterSound(JNIEnv*, jobject, jboolean) {
  return JNI_TRUE;
}
jboolean previewEnabled(JNIEnv*, jobject) {
  return JNI_FALSE;
}

// No frames are delivered yet: Android's answer for a camera that cannot
// start its preview.
void startPreview(JNIEnv* env, jobject) {
  log::w(kTag, "startPreview: a4l does not deliver camera frames yet");
  throw_runtime(env, "startPreview failed");
}

}  // namespace

void register_camera_natives(JNIEnv* env, std::function<bool()> allowed) {
  g_allowed = std::move(allowed);
  jclass cls = env->FindClass("android/hardware/Camera");
  if (cls == nullptr) {
    env->ExceptionClear();
    return;
  }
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
      {"setDisplayOrientation", "(I)V", reinterpret_cast<void*>(noopInt)},
      {"_enableShutterSound", "(Z)Z", reinterpret_cast<void*>(shutterSound)},
      {"setHasPreviewCallback", "(ZZ)V", reinterpret_cast<void*>(noopBools)},
      {"_addCallbackBuffer", "([BI)V", reinterpret_cast<void*>(noopBuffer)},
      {"setPreviewTexture", "(Landroid/graphics/SurfaceTexture;)V",
       reinterpret_cast<void*>(noopObject)},
      {"setPreviewSurface", "(Landroid/view/Surface;)V",
       reinterpret_cast<void*>(noopObject)},
      {"setPreviewCallbackSurface", "(Landroid/view/Surface;)V",
       reinterpret_cast<void*>(noopObject)},
      {"previewEnabled", "()Z", reinterpret_cast<void*>(previewEnabled)},
      {"startPreview", "()V", reinterpret_cast<void*>(startPreview)},
      {"_stopPreview", "()V", reinterpret_cast<void*>(noop)},
      {"native_cancelAutoFocus", "()V", reinterpret_cast<void*>(noop)},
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
