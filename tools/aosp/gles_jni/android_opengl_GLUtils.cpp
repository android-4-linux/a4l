// SPDX-License-Identifier: Apache-2.0
// Provenance: android.opengl.GLUtils native surface — the semantics of AOSP
// frameworks/base/core/jni/android_opengl_GLUtils.cpp (Apache-2.0): upload an
// android.graphics.Bitmap into the currently-bound GL texture via glTexImage2D
// / glTexSubImage2D. a4l reads the Bitmap's pixels through the graphics_jni
// acl_read_bitmap_stored seam and uploads them as the Bitmap stores them, on
// the process's host Mesa libGLESv2 (the same context
// com.google.android.gles_jni.EGLImpl makes current). Needed by apps that load
// GL textures from Bitmaps (e.g. Telegram's IntroActivity intro renderer). No
// GPL-3.0 sources.

#include <GLES2/gl2.h>
#include <jni.h>

#include <dlfcn.h>
#include <cstdint>
#include <vector>

namespace {

// graphics_jni seam: a Bitmap's pixels as it stores them, given its native
// handle (android.graphics.Bitmap.mNativePtr), and the bytes of one pixel.
// Resolved once from the process (libacl_graphics_jni).
using ReadBitmapFn = int (*)(long, void*, std::size_t);
ReadBitmapFn read_bitmap() {
  static auto f = reinterpret_cast<ReadBitmapFn>(
      dlsym(RTLD_DEFAULT, "acl_read_bitmap_stored"));
  return f;
}

// Mixed Java-EGL/native-GL bridging: a SurfaceTexture producer's context is
// bound on the app's native-GL donor %fs, so this Java-side upload must run
// there too (else no current context). The thread is flagged donor-routed by
// egl10's eglMakeCurrent; run_on_donor keys the right donor.
using RouteGetFn = int (*)(void);
using RunOnDonorFn = void (*)(void (*)(void*), void*);
RouteGetFn route_get() {
  static auto f = reinterpret_cast<RouteGetFn>(
      dlsym(RTLD_DEFAULT, "acl_gl_donor_route_get"));
  return f;
}
RunOnDonorFn run_on_donor() {
  static auto f = reinterpret_cast<RunOnDonorFn>(
      dlsym(RTLD_DEFAULT, "acl_gl_run_on_donor"));
  return f;
}
// A Bitmap's pixels, rows packed, and the GL format and type they are in.
struct Pixels {
  std::vector<std::uint8_t> bytes;
  int w = 0, h = 0;
  GLenum format = GL_RGBA, type = GL_UNSIGNED_BYTE;
};

struct TexArgs {
  GLenum target;
  GLint level, xoff, yoff, border;
  bool sub;
  const Pixels* px;
};
void do_tex(void* p) {
  const auto* a = static_cast<TexArgs*>(p);
  const Pixels& px = *a->px;
  GLint align = 4;
  glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  if (a->sub)
    glTexSubImage2D(a->target, a->level, a->xoff, a->yoff, px.w, px.h,
                    px.format, px.type, px.bytes.data());
  else
    glTexImage2D(a->target, a->level, static_cast<GLint>(px.format), px.w, px.h,
                 a->border, px.format, px.type, px.bytes.data());
  glPixelStorei(GL_UNPACK_ALIGNMENT, align);
}

// Upload on the thread pointer the context is current on (see above).
void upload(TexArgs a) {
  RouteGetFn rg = route_get();
  RunOnDonorFn rd = run_on_donor();
  if (rg != nullptr && rd != nullptr && rg())
    rd(do_tex, &a);
  else
    do_tex(&a);
}

jfieldID g_bmp_ptr = nullptr;
jmethodID g_bmp_w = nullptr, g_bmp_h = nullptr;

long bitmap_handle(JNIEnv* env, jobject bitmap) {
  if (bitmap == nullptr)
    return 0;
  if (g_bmp_ptr == nullptr) {
    jclass c = env->GetObjectClass(bitmap);
    g_bmp_ptr = env->GetFieldID(c, "mNativePtr", "J");
    g_bmp_w = env->GetMethodID(c, "getWidth", "()I");
    g_bmp_h = env->GetMethodID(c, "getHeight", "()I");
    env->DeleteLocalRef(c);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      g_bmp_ptr = nullptr;
      return 0;
    }
  }
  return static_cast<long>(env->GetLongField(bitmap, g_bmp_ptr));
}

// The GL format and type of a pixel of `bytes` bytes (acl_read_bitmap_stored).
GLenum gl_format(int bytes) {
  return bytes == 1 ? GL_ALPHA : bytes == 2 ? GL_RGB : GL_RGBA;
}
GLenum gl_type(int bytes) {
  return bytes == 2 ? GL_UNSIGNED_SHORT_5_6_5 : GL_UNSIGNED_BYTE;
}

// Read `bitmap` as it stores its pixels, top row first (GL upload order). On
// Android GL is given the Bitmap's own memory, so the colors of one with alpha
// are premultiplied, and an app blends them as such. false on any gap.
bool bitmap_pixels(JNIEnv* env, jobject bitmap, Pixels* out) {
  const long handle = bitmap_handle(env, bitmap);
  ReadBitmapFn rb = read_bitmap();
  if (handle == 0 || rb == nullptr)
    return false;
  out->w = env->CallIntMethod(bitmap, g_bmp_w);
  out->h = env->CallIntMethod(bitmap, g_bmp_h);
  const int bpp = rb(handle, nullptr, 0);
  if (out->w <= 0 || out->h <= 0 || bpp <= 0)
    return false;
  out->bytes.resize(static_cast<std::size_t>(out->w) *
                    static_cast<std::size_t>(out->h) *
                    static_cast<std::size_t>(bpp));
  out->format = gl_format(bpp);
  out->type = gl_type(bpp);
  return rb(handle, out->bytes.data(), out->bytes.size()) == bpp;
}

// native_texImage2D(target, level, internalformat, bitmap, type, border).
// Uploads in the Bitmap's own format, which GLES2 requires the internal format
// to match, whatever the app named; the app's texcoords own orientation, so no
// flip (matches AOSP).
jint texImage2D(JNIEnv* env,
                jclass,
                jint target,
                jint level,
                jint /*internalformat*/,
                jobject bitmap,
                jint /*type*/,
                jint border) {
  Pixels px;
  if (!bitmap_pixels(env, bitmap, &px))
    return -1;  // GLUtils treats nonzero as error
  upload({static_cast<GLenum>(target), level, 0, 0, border, false, &px});
  return 0;
}

jint texSubImage2D(JNIEnv* env,
                   jclass,
                   jint target,
                   jint level,
                   jint xoffset,
                   jint yoffset,
                   jobject bitmap,
                   jint /*format*/,
                   jint /*type*/) {
  Pixels px;
  if (!bitmap_pixels(env, bitmap, &px))
    return -1;
  upload({static_cast<GLenum>(target), level, xoffset, yoffset, 0, true, &px});
  return 0;
}

// The bytes of one of `bitmap`'s pixels, 4 where that is not known.
int bitmap_bytes(JNIEnv* env, jobject bitmap) {
  const long handle = bitmap_handle(env, bitmap);
  ReadBitmapFn rb = read_bitmap();
  const int bpp = handle != 0 && rb != nullptr ? rb(handle, nullptr, 0) : 0;
  return bpp > 0 ? bpp : 4;
}

jint getInternalFormat(JNIEnv* env, jclass, jobject bitmap) {
  return static_cast<jint>(gl_format(bitmap_bytes(env, bitmap)));
}
jint getType(JNIEnv* env, jclass, jobject bitmap) {
  return static_cast<jint>(gl_type(bitmap_bytes(env, bitmap)));
}

}  // namespace

extern "C" int register_android_opengl_GLUtils(JNIEnv* env) {
  jclass c = env->FindClass("android/opengl/GLUtils");
  if (c == nullptr) {
    env->ExceptionClear();
    return JNI_ERR;
  }
  const JNINativeMethod m[] = {
      {const_cast<char*>("native_texImage2D"),
       const_cast<char*>("(IIILandroid/graphics/Bitmap;II)I"),
       reinterpret_cast<void*>(texImage2D)},
      {const_cast<char*>("native_texSubImage2D"),
       const_cast<char*>("(IIIILandroid/graphics/Bitmap;II)I"),
       reinterpret_cast<void*>(texSubImage2D)},
      {const_cast<char*>("native_getInternalFormat"),
       const_cast<char*>("(Landroid/graphics/Bitmap;)I"),
       reinterpret_cast<void*>(getInternalFormat)},
      {const_cast<char*>("native_getType"),
       const_cast<char*>("(Landroid/graphics/Bitmap;)I"),
       reinterpret_cast<void*>(getType)},
  };
  const int rc = env->RegisterNatives(c, m, 4);
  env->DeleteLocalRef(c);
  return rc == 0 ? 0 : JNI_ERR;
}
