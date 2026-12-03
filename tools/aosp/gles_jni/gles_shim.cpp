// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l shim. Implements AndroidRuntime::registerNativeMethods (the
// one symbol the copied glgen android_opengl_GLES*.cpp use from
// android_runtime/AndroidRuntime.h) as a thin JNIEnv::RegisterNatives, and
// exposes register_acl_gles — the single entry a4l calls to register
// android.opengl.GLES20 + GLES30 onto host Mesa libGLESv2. No GPL-3.0 sources.

#include <jni.h>

#include "android_runtime/AndroidRuntime.h"

// Defined in the copied glgen files (android_opengl_GLES20.cpp / GLES30.cpp)
// and the GLES1 GL10/GL11 bindings (com_google_android_gles_jni_GLImpl.cpp —
// libGDX's checkGL20 inits GLImpl).
extern int register_android_opengl_jni_GLES20(JNIEnv* env);
extern int register_android_opengl_jni_GLES30(JNIEnv* env);
extern int register_com_google_android_gles_jni_GLImpl(JNIEnv* env);
// acl: android.opengl.GLUtils (Bitmap -> glTexImage2D). See
// android_opengl_GLUtils.cpp.
extern "C" int register_android_opengl_GLUtils(JNIEnv* env);

namespace android {
int AndroidRuntime::registerNativeMethods(JNIEnv* env,
                                          const char* className,
                                          const JNINativeMethod* gMethods,
                                          int numMethods) {
  jclass clazz = env->FindClass(className);
  if (clazz == nullptr)
    return JNI_ERR;
  const int rc = env->RegisterNatives(clazz, gMethods, numMethods);
  env->DeleteLocalRef(clazz);
  return rc;
}
}  // namespace android

// What this library was compiled from (the stamp genrule in Android.bp). a4l
// asks for it by name after loading the library. The marker is the same value
// in a form a tool can read out of the file without loading it.
#include "acl_jni_stamp.h"
extern "C" {
__attribute__((
    used,
    visibility("default"))) extern const char acl_gles_jni_stamp_marker[] =
    "A4L_JNI_STAMP:gles:" ACL_JNI_STAMP;
__attribute__((visibility("default"))) const char* acl_gles_jni_stamp() {
  return ACL_JNI_STAMP;
}
}

// a4l entry: register the android.opengl.GLES20/GLES30 natives. Returns 0 on
// success, or the first failing register's JNI_ERR. The class's <clinit> then
// runs _nativeClassInit.
extern "C" int register_acl_gles(JNIEnv* env) {
  if (register_android_opengl_jni_GLES20(env) != 0)
    return JNI_ERR;
  if (register_android_opengl_jni_GLES30(env) != 0)
    return JNI_ERR;
  if (register_com_google_android_gles_jni_GLImpl(env) != 0)
    return JNI_ERR;
  // Best-effort: GLUtils is absent on some framework subsets; don't fail the
  // whole GLES floor for it.
  register_android_opengl_GLUtils(env);
  return 0;
}
