// SPDX-License-Identifier: Apache-2.0
// Provenance: Khronos EGL 1.5 spec, EGL_ANDROID_presentation_time and
// EGL_ANDROID_native_fence_sync + EGL/eglext.h; JNI contract of AOSP
// android.opengl.EGL15 and EGLExt (frameworks/base/core/jni/
// android_opengl_EGL15.cpp, android_opengl_EGLExt.cpp — behavioral: method set,
// signatures, and the wrapper-object handle model). No GPL-3.0 sources.

#include "gfx/egl14_jni.h"

#if ACL_HAVE_GL

// JNINativeMethod.{name,signature} are char* (not const).
#pragma GCC diagnostic ignored "-Wwrite-strings"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <algorithm>
#include <iterator>
#include <vector>
#include "log/log.h"

extern "C" int acl_gl_donor_route_get(void);
extern "C" void acl_gl_run_on_donor(void (*fn)(void*), void* arg);

namespace acl::gfx {
namespace {
constexpr const char* kTag = "acl.gfx.egl15";
static_assert(sizeof(EGLAttrib) == sizeof(jlong));

// One of Java's handle classes, android.opengl.EGL*: a `long`, and the
// object that stands for none. Set in EGL15's _nativeClassInit; EGLExt reads
// only a handle, which EGLObjectHandle has for all of them.
struct Handle {
  jclass cls = nullptr;
  jmethodID ctor = nullptr;
  jobject none = nullptr;
};
Handle g_context, g_display, g_surface, g_sync, g_image;

void* native(JNIEnv* e, jobject o) {
  if (o == nullptr) {
    if (jclass c = e->FindClass("java/lang/IllegalArgumentException"))
      e->ThrowNew(c, "Object is set to null.");
    return nullptr;
  }
  static const jmethodID get = [e] {
    jclass c = e->FindClass("android/opengl/EGLObjectHandle");
    return c != nullptr ? e->GetMethodID(c, "getNativeHandle", "()J") : nullptr;
  }();
  return get != nullptr ? reinterpret_cast<void*>(e->CallLongMethod(o, get))
                        : nullptr;
}

jobject wrap(JNIEnv* e, const Handle& h, void* v) {
  if (v == nullptr || h.cls == nullptr)
    return h.none;
  return e->NewObject(h.cls, h.ctor, reinterpret_cast<jlong>(v));
}

void JNICALL EGL15_nativeClassInit(JNIEnv* e, jclass egl15) {
  struct {
    Handle* handle;
    const char* cls;
    const char* field;
    const char* sig;
  } const kinds[] = {
      {&g_context, "android/opengl/EGLContext", "EGL_NO_CONTEXT",
       "Landroid/opengl/EGLContext;"},
      {&g_display, "android/opengl/EGLDisplay", "EGL_NO_DISPLAY",
       "Landroid/opengl/EGLDisplay;"},
      {&g_surface, "android/opengl/EGLSurface", "EGL_NO_SURFACE",
       "Landroid/opengl/EGLSurface;"},
      {&g_sync, "android/opengl/EGLSync", "EGL_NO_SYNC",
       "Landroid/opengl/EGLSync;"},
      {&g_image, "android/opengl/EGLImage", "EGL_NO_IMAGE",
       "Landroid/opengl/EGLImage;"},
  };
  for (const auto& k : kinds) {
    jclass c = e->FindClass(k.cls);
    if (c == nullptr)
      return;  // the class initializer fails with this
    k.handle->cls = static_cast<jclass>(e->NewGlobalRef(c));
    k.handle->ctor = e->GetMethodID(c, "<init>", "(J)V");
    jobject none = e->NewObject(c, k.handle->ctor, jlong{0});
    k.handle->none = e->NewGlobalRef(none);
    e->SetStaticObjectField(egl15, e->GetStaticFieldID(egl15, k.field, k.sig),
                            none);
    e->DeleteLocalRef(none);
    e->DeleteLocalRef(c);
  }
}

// Makes a call that needs the current context where the context is: a thread
// that draws on one of a4l's surfaces has it bound for native GL
// (egl_app_make_current).
template <typename F>
void with_context(F& f) {
  if (acl_gl_donor_route_get() == 0) {
    f();
    return;
  }
  acl_gl_run_on_donor([](void* p) { (*static_cast<F*>(p))(); }, &f);
}

// The attributes from `offset` on, ended by EGL_NONE whether the app did or
// not. False with an exception pending for what Android refuses.
bool attributes(JNIEnv* e,
                jlongArray list,
                jint offset,
                std::vector<EGLAttrib>* out) {
  const char* wrong = list == nullptr ? "attrib_list == null"
                      : offset < 0    ? "offset < 0"
                                      : nullptr;
  if (wrong != nullptr) {
    if (jclass c = e->FindClass("java/lang/IllegalArgumentException"))
      e->ThrowNew(c, wrong);
    return false;
  }
  const jsize n = std::max(0, e->GetArrayLength(list) - offset);
  std::vector<jlong> v(static_cast<std::size_t>(n));
  e->GetLongArrayRegion(list, offset, n, v.data());
  out->assign(v.begin(), v.end());
  out->push_back(EGL_NONE);
  return e->ExceptionCheck() == JNI_FALSE;
}

jobject JNICALL EGL15_eglCreateSync(JNIEnv* e,
                                    jclass,
                                    jobject dpy,
                                    jint type,
                                    jlongArray list,
                                    jint offset) {
  std::vector<EGLAttrib> attribs;
  EGLDisplay const d = native(e, dpy);
  if (e->ExceptionCheck() == JNI_TRUE || !attributes(e, list, offset, &attribs))
    return nullptr;
  EGLSync s = EGL_NO_SYNC;
  auto make = [&] {
    s = eglCreateSync(d, static_cast<EGLenum>(type), attribs.data());
  };
  with_context(make);
  return wrap(e, g_sync, s);
}

jboolean JNICALL EGL15_eglGetSyncAttrib(JNIEnv* e,
                                        jclass,
                                        jobject dpy,
                                        jobject sync,
                                        jint attribute,
                                        jlongArray value,
                                        jint offset) {
  EGLDisplay const d = native(e, dpy);
  EGLSync const s = e->ExceptionCheck() == JNI_TRUE ? nullptr : native(e, sync);
  if (e->ExceptionCheck() == JNI_TRUE)
    return JNI_FALSE;
  if (value == nullptr || offset < 0) {
    if (jclass c = e->FindClass("java/lang/IllegalArgumentException"))
      e->ThrowNew(c, value == nullptr ? "value == null" : "offset < 0");
    return JNI_FALSE;
  }
  EGLAttrib v = 0;
  if (eglGetSyncAttrib(d, s, attribute, &v) != EGL_TRUE)
    return JNI_FALSE;
  const jlong out = v;
  e->SetLongArrayRegion(value, offset, 1, &out);
  return JNI_TRUE;
}

jboolean JNICALL EGL15_eglDestroySync(JNIEnv* e,
                                      jclass,
                                      jobject dpy,
                                      jobject sync) {
  EGLDisplay const d = native(e, dpy);
  EGLSync const s = e->ExceptionCheck() == JNI_TRUE ? nullptr : native(e, sync);
  return e->ExceptionCheck() == JNI_FALSE && eglDestroySync(d, s) == EGL_TRUE;
}

jint JNICALL EGL15_eglClientWaitSync(JNIEnv* e,
                                     jclass,
                                     jobject dpy,
                                     jobject sync,
                                     jint flags,
                                     jlong timeout) {
  EGLDisplay const d = native(e, dpy);
  EGLSync const s = e->ExceptionCheck() == JNI_TRUE ? nullptr : native(e, sync);
  if (e->ExceptionCheck() == JNI_TRUE)
    return EGL_FALSE;
  EGLint got = EGL_FALSE;
  auto wait = [&] {
    got = eglClientWaitSync(d, s, flags, static_cast<EGLTime>(timeout));
  };
  with_context(wait);
  return got;
}

jboolean JNICALL
EGL15_eglWaitSync(JNIEnv* e, jclass, jobject dpy, jobject sync, jint flags) {
  EGLDisplay const d = native(e, dpy);
  EGLSync const s = e->ExceptionCheck() == JNI_TRUE ? nullptr : native(e, sync);
  if (e->ExceptionCheck() == JNI_TRUE)
    return JNI_FALSE;
  EGLBoolean ok = EGL_FALSE;
  auto wait = [&] { ok = eglWaitSync(d, s, flags); };
  with_context(wait);
  return ok == EGL_TRUE;
}

jobject JNICALL EGL15_eglGetPlatformDisplay(JNIEnv* e,
                                            jclass,
                                            jint platform,
                                            jlong display,
                                            jlongArray list,
                                            jint offset) {
  std::vector<EGLAttrib> attribs;
  if (!attributes(e, list, offset, &attribs))
    return nullptr;
  return wrap(
      e, g_display,
      eglGetPlatformDisplay(static_cast<EGLenum>(platform),
                            reinterpret_cast<void*>(display), attribs.data()));
}

// Android refuses both the same way: a Java Buffer is no native window.
jobject JNICALL EGL15_platformSurface(JNIEnv* e,
                                      jclass,
                                      jobject,
                                      jobject,
                                      jobject,
                                      jlongArray,
                                      jint) {
  if (jclass c = e->FindClass("java/lang/UnsupportedOperationException"))
    e->ThrowNew(c, "not a native window or pixmap");
  return nullptr;
}

jobject JNICALL EGL15_eglCreateImage(JNIEnv* e,
                                     jclass,
                                     jobject dpy,
                                     jobject ctx,
                                     jint target,
                                     jlong buffer,
                                     jlongArray list,
                                     jint offset) {
  std::vector<EGLAttrib> attribs;
  EGLDisplay const d = native(e, dpy);
  EGLContext const c =
      e->ExceptionCheck() == JNI_TRUE ? nullptr : native(e, ctx);
  if (e->ExceptionCheck() == JNI_TRUE || !attributes(e, list, offset, &attribs))
    return nullptr;
  EGLImage image = EGL_NO_IMAGE;
  auto make = [&] {
    image = eglCreateImage(d, c, static_cast<EGLenum>(target),
                           reinterpret_cast<EGLClientBuffer>(buffer),
                           attribs.data());
  };
  with_context(make);
  return wrap(e, g_image, image);
}

jboolean JNICALL EGL15_eglDestroyImage(JNIEnv* e,
                                       jclass,
                                       jobject dpy,
                                       jobject image) {
  EGLDisplay const d = native(e, dpy);
  EGLImage const i =
      e->ExceptionCheck() == JNI_TRUE ? nullptr : native(e, image);
  return e->ExceptionCheck() == JNI_FALSE && eglDestroyImage(d, i) == EGL_TRUE;
}

void JNICALL EGLExt_nativeClassInit(JNIEnv*, jclass) {}

// The time a frame is for. Mesa has no EGL_ANDROID_presentation_time: the
// frame is then shown as it comes, as native code is answered
// (acl_egl_presentation_time_android).
jboolean JNICALL EGLExt_eglPresentationTime(JNIEnv* e,
                                            jclass,
                                            jobject dpy,
                                            jobject surface,
                                            jlong time) {
  static const auto set = reinterpret_cast<PFNEGLPRESENTATIONTIMEANDROIDPROC>(
      eglGetProcAddress("eglPresentationTimeANDROID"));
  EGLDisplay const d = native(e, dpy);
  EGLSurface const s =
      e->ExceptionCheck() == JNI_TRUE ? nullptr : native(e, surface);
  if (e->ExceptionCheck() == JNI_TRUE)
    return JNI_FALSE;
  return set == nullptr || set(d, s, time) == EGL_TRUE;
}

// -1 (EGL_NO_NATIVE_FENCE_FD_ANDROID) where the driver has no such fences.
jint JNICALL EGLExt_eglDupNativeFenceFD(JNIEnv* e,
                                        jclass,
                                        jobject dpy,
                                        jobject sync) {
  static const auto dup = reinterpret_cast<PFNEGLDUPNATIVEFENCEFDANDROIDPROC>(
      eglGetProcAddress("eglDupNativeFenceFDANDROID"));
  EGLDisplay const d = native(e, dpy);
  EGLSync const s = e->ExceptionCheck() == JNI_TRUE ? nullptr : native(e, sync);
  if (e->ExceptionCheck() == JNI_TRUE || dup == nullptr)
    return EGL_NO_NATIVE_FENCE_FD_ANDROID;
  return dup(d, s);
}

const JNINativeMethod kEgl15[] = {
    {"_nativeClassInit", "()V", reinterpret_cast<void*>(EGL15_nativeClassInit)},
    {"eglCreateSync",
     "(Landroid/opengl/EGLDisplay;I[JI)Landroid/opengl/EGLSync;",
     reinterpret_cast<void*>(EGL15_eglCreateSync)},
    {"eglGetSyncAttrib",
     "(Landroid/opengl/EGLDisplay;Landroid/opengl/EGLSync;I[JI)Z",
     reinterpret_cast<void*>(EGL15_eglGetSyncAttrib)},
    {"eglDestroySync", "(Landroid/opengl/EGLDisplay;Landroid/opengl/EGLSync;)Z",
     reinterpret_cast<void*>(EGL15_eglDestroySync)},
    {"eglClientWaitSync",
     "(Landroid/opengl/EGLDisplay;Landroid/opengl/EGLSync;IJ)I",
     reinterpret_cast<void*>(EGL15_eglClientWaitSync)},
    {"eglGetPlatformDisplay", "(IJ[JI)Landroid/opengl/EGLDisplay;",
     reinterpret_cast<void*>(EGL15_eglGetPlatformDisplay)},
    {"eglCreatePlatformWindowSurface",
     "(Landroid/opengl/EGLDisplay;Landroid/opengl/EGLConfig;Ljava/nio/"
     "Buffer;[JI)Landroid/opengl/EGLSurface;",
     reinterpret_cast<void*>(EGL15_platformSurface)},
    {"eglCreatePlatformPixmapSurface",
     "(Landroid/opengl/EGLDisplay;Landroid/opengl/EGLConfig;Ljava/nio/"
     "Buffer;[JI)Landroid/opengl/EGLSurface;",
     reinterpret_cast<void*>(EGL15_platformSurface)},
    {"eglWaitSync", "(Landroid/opengl/EGLDisplay;Landroid/opengl/EGLSync;I)Z",
     reinterpret_cast<void*>(EGL15_eglWaitSync)},
    {"eglCreateImage",
     "(Landroid/opengl/EGLDisplay;Landroid/opengl/EGLContext;IJ[JI)Landroid/"
     "opengl/EGLImage;",
     reinterpret_cast<void*>(EGL15_eglCreateImage)},
    {"eglDestroyImage",
     "(Landroid/opengl/EGLDisplay;Landroid/opengl/EGLImage;)Z",
     reinterpret_cast<void*>(EGL15_eglDestroyImage)},
};

const JNINativeMethod kEglExt[] = {
    {"_nativeClassInit", "()V",
     reinterpret_cast<void*>(EGLExt_nativeClassInit)},
    {"eglPresentationTimeANDROID",
     "(Landroid/opengl/EGLDisplay;Landroid/opengl/EGLSurface;J)Z",
     reinterpret_cast<void*>(EGLExt_eglPresentationTime)},
    {"eglDupNativeFenceFDANDROIDImpl",
     "(Landroid/opengl/EGLDisplay;Landroid/opengl/EGLSync;)I",
     reinterpret_cast<void*>(EGLExt_eglDupNativeFenceFD)},
};

jint bind(JNIEnv* env, const char* cls, const JNINativeMethod* m, jint n) {
  jclass c = env->FindClass(cls);
  if (c == nullptr) {
    env->ExceptionClear();
    log::w(kTag, "{} not found", cls);
    return JNI_ERR;
  }
  const jint rc = env->RegisterNatives(c, m, n);
  env->DeleteLocalRef(c);
  if (rc != JNI_OK) {
    env->ExceptionClear();
    log::w(kTag, "{}: RegisterNatives failed (rc={})", cls, rc);
  }
  return rc;
}

}  // namespace

jint register_egl15(JNIEnv* env) {
  const jint a = bind(env, "android/opengl/EGL15", kEgl15,
                      static_cast<jint>(std::size(kEgl15)));
  const jint b = bind(env, "android/opengl/EGLExt", kEglExt,
                      static_cast<jint>(std::size(kEglExt)));
  return a != JNI_OK ? a : b;
}

}  // namespace acl::gfx

#endif  // ACL_HAVE_GL
