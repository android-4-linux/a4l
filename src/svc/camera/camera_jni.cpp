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

#include "log/log.h"
#include "svc/camera/camera.h"

namespace acl::svc::camera {
namespace {

constexpr const char* kTag = "acl.svc.camera.jni";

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

}  // namespace

void register_camera_natives(JNIEnv* env) {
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
