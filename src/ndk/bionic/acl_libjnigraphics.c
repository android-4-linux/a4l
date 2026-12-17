// SPDX-License-Identifier: Apache-2.0
// Provenance: signatures from the NDK <android/bitmap.h> stable API (AOSP,
// Apache-2.0). No GPL-3.0 sources.
//
// Staged as bionic libjnigraphics.so. A native lib DT_NEEDs it for the three
// AndroidBitmap_* entrypoints, which lock a java.graphics.Bitmap's pixels for
// direct native access (image codecs, blurs, QR scanners). Telegram's
// Utilities.stackBlurBitmap is the motivating case: it locks a downsampled
// Bitmap, blurs it in place, and unlocks — with a stub lock (returning
// BAD_PARAMETER) the blur never runs, so the un-blurred downsampled image is
// upscaled = blocky/splotchy.
//
// The pixels live in a4l's host-side SkBitmap (a different linker namespace /
// %fs from this bionic shim), so rather than reach across the boundary we go
// through the app's real JNIEnv (already bridged by the NDK loader): lockPixels
// copies the pixels OUT via Bitmap.copyPixelsToBuffer into a heap buffer the
// caller mutates; unlockPixels copies them BACK via copyPixelsFromBuffer. Both
// give the pixels in the Bitmap's own format, rows getRowBytes() apart, as
// getInfo describes them: RGBA bytes, RGB_565 or ALPHA_8. Lent as 32 bits
// whatever the format, an RGB_565 Bitmap YouTube decoded a thumbnail into
// came out twice side by side in its upper half, in false colors.
#include <jni.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>

// Mirrors <android/bitmap.h> so callers link cleanly.
typedef struct {
  uint32_t width;
  uint32_t height;
  uint32_t stride;
  int32_t format;
  uint32_t flags;
} AndroidBitmapInfo;

#define ANDROID_BITMAP_RESULT_SUCCESS 0
#define ANDROID_BITMAP_RESULT_BAD_PARAMETER (-1)
#define ANDROID_BITMAP_FORMAT_NONE 0
#define ANDROID_BITMAP_FORMAT_RGBA_8888 1
#define ANDROID_BITMAP_FORMAT_RGB_565 4
#define ANDROID_BITMAP_FORMAT_A_8 8

#define EXPORT __attribute__((visibility("default")))

// Registry of locked bitmaps: the copy-out buffer + the geometry to copy back
// on unlock. Keyed by Bitmap.mNativePtr (stable across the paired lock/unlock
// calls on the same Bitmap).
typedef struct LockEntry {
  jlong key;
  void* buf;
  size_t size;
  struct LockEntry* next;
} LockEntry;
static LockEntry* g_locks = 0;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

static int bmp_int(JNIEnv* env, jobject b, const char* name) {
  jclass c = (*env)->GetObjectClass(env, b);
  jmethodID m = (*env)->GetMethodID(env, c, name, "()I");
  (*env)->DeleteLocalRef(env, c);
  if (!m) {
    (*env)->ExceptionClear(env);
    return -1;
  }
  int v = (*env)->CallIntMethod(env, b, m);
  if ((*env)->ExceptionCheck(env)) {
    (*env)->ExceptionClear(env);
    return -1;
  }
  return v;
}

// Calls Bitmap.`name`(buffer over `buf`): copyPixelsToBuffer or
// copyPixelsFromBuffer. Whether it went through.
static int bmp_copy(JNIEnv* env,
                    jobject b,
                    const char* name,
                    void* buf,
                    size_t size) {
  jclass c = (*env)->GetObjectClass(env, b);
  jmethodID m = (*env)->GetMethodID(env, c, name, "(Ljava/nio/Buffer;)V");
  (*env)->DeleteLocalRef(env, c);
  jobject bytes =
      m ? (*env)->NewDirectByteBuffer(env, buf, (jlong)size) : (jobject)0;
  if (bytes)
    (*env)->CallVoidMethod(env, b, m, bytes);
  const int ok = bytes != 0 && !(*env)->ExceptionCheck(env);
  if (!ok)
    (*env)->ExceptionClear(env);
  if (bytes)
    (*env)->DeleteLocalRef(env, bytes);
  return ok;
}

static jlong bmp_native_ptr(JNIEnv* env, jobject b) {
  jclass c = (*env)->GetObjectClass(env, b);
  jfieldID f = (*env)->GetFieldID(env, c, "mNativePtr", "J");
  (*env)->DeleteLocalRef(env, c);
  if (!f) {
    (*env)->ExceptionClear(env);
    return 0;
  }
  return (*env)->GetLongField(env, b, f);
}

EXPORT int AndroidBitmap_getInfo(JNIEnv* env,
                                 jobject bmp,
                                 AndroidBitmapInfo* info) {
  if (!env || !bmp || !info)
    return ANDROID_BITMAP_RESULT_BAD_PARAMETER;
  int w = bmp_int(env, bmp, "getWidth");
  int h = bmp_int(env, bmp, "getHeight");
  int rb = bmp_int(env, bmp, "getRowBytes");
  if (w <= 0 || h <= 0 || rb <= 0)
    return ANDROID_BITMAP_RESULT_BAD_PARAMETER;
  info->width = (uint32_t)w;
  info->height = (uint32_t)h;
  info->stride = (uint32_t)rb;
  int bpp = rb / w;
  info->format = (bpp >= 4)   ? ANDROID_BITMAP_FORMAT_RGBA_8888
                 : (bpp == 2) ? ANDROID_BITMAP_FORMAT_RGB_565
                 : (bpp == 1) ? ANDROID_BITMAP_FORMAT_A_8
                              : ANDROID_BITMAP_FORMAT_NONE;
  info->flags = 0;
  return ANDROID_BITMAP_RESULT_SUCCESS;
}

EXPORT int AndroidBitmap_lockPixels(JNIEnv* env, jobject bmp, void** addr) {
  if (!env || !bmp || !addr)
    return ANDROID_BITMAP_RESULT_BAD_PARAMETER;
  *addr = 0;
  const int h = bmp_int(env, bmp, "getHeight");
  const int rb = bmp_int(env, bmp, "getRowBytes");
  if (h <= 0 || rb <= 0)
    return ANDROID_BITMAP_RESULT_BAD_PARAMETER;
  const size_t size = (size_t)rb * (size_t)h;
  void* buf = calloc(1, size);
  LockEntry* e = (LockEntry*)malloc(sizeof(LockEntry));
  if (!buf || !e || !bmp_copy(env, bmp, "copyPixelsToBuffer", buf, size)) {
    free(buf);
    free(e);
    return ANDROID_BITMAP_RESULT_BAD_PARAMETER;
  }
  e->key = bmp_native_ptr(env, bmp);
  e->buf = buf;
  e->size = size;
  pthread_mutex_lock(&g_mu);
  e->next = g_locks;
  g_locks = e;
  pthread_mutex_unlock(&g_mu);
  *addr = buf;
  return ANDROID_BITMAP_RESULT_SUCCESS;
}

EXPORT int AndroidBitmap_unlockPixels(JNIEnv* env, jobject bmp) {
  if (!env || !bmp)
    return ANDROID_BITMAP_RESULT_BAD_PARAMETER;
  const jlong key = bmp_native_ptr(env, bmp);
  LockEntry* e = 0;
  LockEntry** pp;
  pthread_mutex_lock(&g_mu);
  for (pp = &g_locks; *pp; pp = &(*pp)->next) {
    if ((*pp)->key == key) {
      e = *pp;
      *pp = e->next;
      break;
    }
  }
  pthread_mutex_unlock(&g_mu);
  if (!e)
    return ANDROID_BITMAP_RESULT_SUCCESS;  // never locked (or already
                                           // committed)
  bmp_copy(env, bmp, "copyPixelsFromBuffer", e->buf, e->size);
  free(e->buf);
  free(e);
  return ANDROID_BITMAP_RESULT_SUCCESS;
}
