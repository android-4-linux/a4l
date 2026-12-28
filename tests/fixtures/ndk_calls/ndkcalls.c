// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; the NDK calls as
// <android/imagedecoder.h>, <android/choreographer.h>, <android/sync.h> and
// <media/NdkMediaDrm.h> document them. No GPL-3.0 sources.
//
// AImageDecoder, AChoreographer's refresh rate callbacks, libsync and
// AMediaDrm, as an app's native code uses them. Main.java describes the
// pictures. Each case logs "NC: <case> ok" or "NC: <case> FAIL <why>".
#include <android/bitmap.h>
#include <android/choreographer.h>
#include <android/data_space.h>
#include <android/imagedecoder.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/sharedmem.h>
#include <android/sharedmem_jni.h>
#include <android/sync.h>
#include <dlfcn.h>
#include <drm/drm.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <linux/sync_file.h>
#include <media/NdkMediaCrypto.h>
#include <media/NdkMediaDrm.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#define LOG(...) \
  __android_log_print(ANDROID_LOG_INFO, "acl", "NC: " __VA_ARGS__)
// Ends the case, with what was wrong.
#define CHECK(ok, ...)                         \
  do {                                         \
    if (!(ok)) {                               \
      char why[160];                           \
      snprintf(why, sizeof(why), __VA_ARGS__); \
      LOG("%s FAIL %s", name, why);            \
      AImageDecoder_delete(d);                 \
      return;                                  \
    }                                          \
  } while (0)

enum { W = 16, H = 8 };
static const uint8_t kRed[4] = {255, 0, 0, 255}, kBlue[4] = {0, 0, 255, 255};

// Within what JPEG and a blend lose.
static int is(const uint8_t* p, const uint8_t* want, int slack) {
  for (int i = 0; i < 4; ++i) {
    const int off = p[i] - want[i];
    if (off > slack || off < -slack)
      return 0;
  }
  return 1;
}
#define RGBA(p) (p)[0], (p)[1], (p)[2], (p)[3]

static void header(const uint8_t* png, size_t n) {
  const char* name = "header";
  AImageDecoder* d = NULL;
  int r = AImageDecoder_createFromBuffer(png, n, &d);
  CHECK(r == 0 && d != NULL, "create = %d", r);
  const AImageDecoderHeaderInfo* h = AImageDecoder_getHeaderInfo(d);
  const int w = AImageDecoderHeaderInfo_getWidth(h),
            t = AImageDecoderHeaderInfo_getHeight(h);
  CHECK(w == W && t == H, "size %dx%d", w, t);
  const char* mime = AImageDecoderHeaderInfo_getMimeType(h);
  CHECK(mime != NULL && strcmp(mime, "image/png") == 0, "type %s", mime);
  r = AImageDecoderHeaderInfo_getAndroidBitmapFormat(h);
  CHECK(r == ANDROID_BITMAP_FORMAT_RGBA_8888, "format %d", r);
  r = AImageDecoderHeaderInfo_getAlphaFlags(h);
  CHECK(r == ANDROID_BITMAP_FLAGS_ALPHA_PREMUL, "alpha %d", r);
  r = AImageDecoderHeaderInfo_getDataSpace(h);
  CHECK(r == ADATASPACE_SRGB, "data space 0x%x", r);
  const size_t stride = AImageDecoder_getMinimumStride(d);
  CHECK(stride == W * 4, "stride %zu", stride);
  LOG("%s ok", name);
  AImageDecoder_delete(d);
}

static void decode(const uint8_t* png, size_t n) {
  const char* name = "decode";
  AImageDecoder* d = NULL;
  static uint8_t px[H][W + 2][4];
  int r = AImageDecoder_createFromBuffer(png, n, &d);
  CHECK(r == 0, "create = %d", r);
  r = AImageDecoder_decodeImage(d, px, sizeof(px[0]), sizeof(px) - 4 * 2 - 1);
  CHECK(r == ANDROID_IMAGE_DECODER_BAD_PARAMETER, "a short buffer = %d", r);
  r = AImageDecoder_decodeImage(d, px, sizeof(px[0]), sizeof(px));
  CHECK(r == 0, "decode = %d", r);
  const uint8_t premul[4] = {0, 0, 128, 128};
  CHECK(is(px[0][0], kRed, 0), "left %d,%d,%d,%d", RGBA(px[0][0]));
  CHECK(is(px[0][15], kBlue, 0), "right %d,%d,%d,%d", RGBA(px[0][15]));
  CHECK(is(px[7][15], premul, 1), "alpha %d,%d,%d,%d", RGBA(px[7][15]));
  r = AImageDecoder_setUnpremultipliedRequired(d, true);
  CHECK(r == 0, "unpremultiplied = %d", r);
  r = AImageDecoder_decodeImage(d, px, sizeof(px[0]), sizeof(px));
  const uint8_t plain[4] = {0, 0, 255, 128};
  CHECK(r == 0 && is(px[7][15], plain, 1), "a second time = %d: %d,%d,%d,%d", r,
        RGBA(px[7][15]));
  r = AImageDecoder_setAndroidBitmapFormat(d, ANDROID_BITMAP_FORMAT_RGB_565);
  CHECK(r == ANDROID_IMAGE_DECODER_INVALID_CONVERSION, "565 with alpha = %d",
        r);
  LOG("%s ok", name);
  AImageDecoder_delete(d);
}

static void scale_and_crop(const uint8_t* png, size_t n) {
  const char* name = "scale-crop";
  AImageDecoder* d = NULL;
  static uint8_t px[12][20][4];
  int r = AImageDecoder_createFromBuffer(png, n, &d);
  CHECK(r == 0, "create = %d", r);
  r = AImageDecoder_setTargetSize(d, 32, 16);
  CHECK(r == 0, "target size = %d", r);
  r = AImageDecoder_setCrop(d, (ARect){6, 2, 26, 33});
  CHECK(r == ANDROID_IMAGE_DECODER_BAD_PARAMETER, "a crop too tall = %d", r);
  r = AImageDecoder_setCrop(d, (ARect){6, 0, 26, 12});
  CHECK(r == 0, "crop = %d", r);
  const size_t stride = AImageDecoder_getMinimumStride(d);
  CHECK(stride == sizeof(px[0]), "stride %zu", stride);
  r = AImageDecoder_decodeImage(d, px, stride, sizeof(px));
  CHECK(r == 0, "decode = %d", r);
  // The colors meet at 16 of 32, which is 10 of the 20 left by the crop.
  CHECK(is(px[0][7], kRed, 0), "left of the edge %d,%d,%d,%d", RGBA(px[0][7]));
  CHECK(is(px[0][12], kBlue, 0), "right of it %d,%d,%d,%d", RGBA(px[0][12]));
  int32_t w = 0, h = 0;
  r = AImageDecoder_computeSampledSize(d, 2, &w, &h);
  CHECK(r == 0 && w == W / 2 && h == H / 2, "sampled %d: %dx%d", r, w, h);
  LOG("%s ok", name);
  AImageDecoder_delete(d);
}

// Turned a quarter clockwise: 8 wide and 16 high, red above blue.
static void turned(const uint8_t* jpeg, size_t n) {
  const char* name = "orientation";
  AImageDecoder* d = NULL;
  static uint8_t px[W][H][4];
  int r = AImageDecoder_createFromBuffer(jpeg, n, &d);
  CHECK(r == 0, "create = %d", r);
  const AImageDecoderHeaderInfo* h = AImageDecoder_getHeaderInfo(d);
  const int w = AImageDecoderHeaderInfo_getWidth(h),
            t = AImageDecoderHeaderInfo_getHeight(h);
  CHECK(w == H && t == W, "size %dx%d", w, t);
  r = AImageDecoderHeaderInfo_getAlphaFlags(h);
  CHECK(r == ANDROID_BITMAP_FLAGS_ALPHA_OPAQUE, "alpha %d", r);
  r = AImageDecoder_decodeImage(d, px, sizeof(px[0]), sizeof(px));
  CHECK(r == 0, "decode = %d", r);
  CHECK(is(px[2][4], kRed, 12), "top %d,%d,%d,%d", RGBA(px[2][4]));
  CHECK(is(px[13][4], kBlue, 12), "bottom %d,%d,%d,%d", RGBA(px[13][4]));
  LOG("%s ok", name);
  AImageDecoder_delete(d);
}

static void from_file(const char* path) {
  const char* name = "file";
  AImageDecoder* d = NULL;
  static uint8_t px[H][W][4];
  const int fd = open(path, O_RDONLY | O_CLOEXEC);
  CHECK(fd > 0 && lseek(fd, 7, SEEK_SET) == 7, "no file");
  int r = AImageDecoder_createFromFd(fd, &d);
  const long at = (long)lseek(fd, 0, SEEK_CUR);
  close(fd);  // the decoder does not need it
  CHECK(r == 0, "create = %d", r);
  CHECK(at == 7, "the descriptor moved to %ld", at);
  r = AImageDecoder_decodeImage(d, px, sizeof(px[0]), sizeof(px));
  CHECK(r == 0 && is(px[0][0], kRed, 0), "decode = %d", r);
  LOG("%s ok", name);
  AImageDecoder_delete(d);
}

static void bad(const uint8_t* png, size_t n) {
  const char* name = "bad-input";
  AImageDecoder* d = NULL;
  static const char kText[] = "this is no picture, and never was one";
  static uint8_t px[H][W][4];
  int r = AImageDecoder_createFromBuffer(kText, sizeof(kText), &d);
  CHECK(r == ANDROID_IMAGE_DECODER_UNSUPPORTED_FORMAT && d == NULL, "text = %s",
        AImageDecoder_resultToString(r));
  r = AImageDecoder_createFromBuffer(png, n - 24, &d);
  CHECK(r == 0, "a cut picture = %d", r);
  r = AImageDecoder_decodeImage(d, px, sizeof(px[0]), sizeof(px));
  CHECK(
      r == ANDROID_IMAGE_DECODER_INCOMPLETE || r == ANDROID_IMAGE_DECODER_ERROR,
      "decoding it = %s", AImageDecoder_resultToString(r));
  LOG("%s ok", name);
  AImageDecoder_delete(d);
}

// Each of two callbacks hears the rate once. The first takes the third off
// before its turn comes.
struct rates {
  AChoreographer* c;
  int calls[3];
  int64_t period;
};
static void third(int64_t period, void* data) {
  (void)period;
  ((struct rates*)data)->calls[2]++;
}
static void first(int64_t period, void* data) {
  struct rates* s = (struct rates*)data;
  s->calls[0]++;
  s->period = period;
  AChoreographer_unregisterRefreshRateCallback(s->c, third, s);
}
static void second(int64_t period, void* data) {
  (void)period;
  ((struct rates*)data)->calls[1]++;
}
static void* rate_thread(void* out) {
  struct rates* s = (struct rates*)out;
  ALooper_prepare(0);
  s->c = AChoreographer_getInstance();
  if (s->c == NULL)
    return NULL;
  AChoreographer_registerRefreshRateCallback(s->c, first, s);
  AChoreographer_registerRefreshRateCallback(s->c, first, s);  // no second one
  AChoreographer_registerRefreshRateCallback(s->c, second, s);
  AChoreographer_registerRefreshRateCallback(s->c, third, s);
  for (int i = 0; i < 10; ++i)
    ALooper_pollOnce(30, NULL, NULL, NULL);
  return NULL;
}
static void rate(void) {
  const char* name = "refresh-rate";
  AImageDecoder* d = NULL;
  struct rates s = {0};
  pthread_t t;
  CHECK(pthread_create(&t, NULL, rate_thread, &s) == 0, "no thread");
  pthread_join(t, NULL);
  CHECK(s.calls[0] == 1 && s.calls[1] == 1 && s.calls[2] == 0,
        "called %d, %d and %d times", s.calls[0], s.calls[1], s.calls[2]);
  CHECK(s.period > 1000000 && s.period < 100000000, "period %lld ns",
        (long long)s.period);
  LOG("%s ok", name);
}

// The pictures are decoded on a thread Java knows nothing of, as a renderer's
// own threads do.
struct pictures {
  const uint8_t *png, *jpeg;
  size_t png_size, jpeg_size;
  const char* file;
};
static void* picture_thread(void* data) {
  const struct pictures* p = (const struct pictures*)data;
  header(p->png, p->png_size);
  decode(p->png, p->png_size);
  scale_and_crop(p->png, p->png_size);
  turned(p->jpeg, p->jpeg_size);
  from_file(p->file);
  bad(p->png, p->png_size);
  return NULL;
}

// The PNG's red half is written with AImageDecoder into a Bitmap of `format`,
// through AndroidBitmap_lockPixels, as YouTube does its thumbnails. The Bitmap
// has `first` as the bytes of each pixel; Java looks at it afterwards.
JNIEXPORT void JNICALL Java_com_acl_ndkcalls_Main_draw(JNIEnv* env,
                                                       jclass c,
                                                       jobject bitmap,
                                                       jstring label,
                                                       jint format,
                                                       jint pixel_bytes,
                                                       jbyteArray first,
                                                       jbyteArray png) {
  (void)c;
  char name[32] = "";
  (*env)->GetStringUTFRegion(env, label, 0,
                             (*env)->GetStringUTFLength(env, label), name);
  AImageDecoder* d = NULL;
  jbyte want[4];
  (*env)->GetByteArrayRegion(env, first, 0, pixel_bytes, want);
  AndroidBitmapInfo info;
  int r = AndroidBitmap_getInfo(env, bitmap, &info);
  CHECK(r == 0 && info.width == W && info.height == H && info.format == format,
        "info: result %d, %ux%u, format %d", r, info.width, info.height,
        info.format);
  CHECK(info.stride == (uint32_t)(W * pixel_bytes), "stride %u", info.stride);
  uint8_t* px = NULL;
  r = AndroidBitmap_lockPixels(env, bitmap, (void**)&px);
  CHECK(r == 0 && px != NULL, "lock %d", r);
  for (int i = 0; i < W * H; ++i)
    CHECK(memcmp(px + i * pixel_bytes, want, (size_t)pixel_bytes) == 0,
          "pixel %d is not what Java filled it with", i);
  if (format == ANDROID_BITMAP_FORMAT_A_8) {
    for (int i = 0; i < W * H; ++i)
      px[i] = (uint8_t)i;
  } else {
    jbyte* bytes = (*env)->GetByteArrayElements(env, png, NULL);
    r = AImageDecoder_createFromBuffer(
        bytes, (size_t)(*env)->GetArrayLength(env, png), &d);
    if (r == 0)
      r = AImageDecoder_setAndroidBitmapFormat(d, format);
    if (r == 0)
      r = AImageDecoder_decodeImage(d, px, info.stride, info.stride * H);
    AImageDecoder_delete(d);
    d = NULL;
    (*env)->ReleaseByteArrayElements(env, png, bytes, JNI_ABORT);
    CHECK(r == 0, "decode %d", r);
  }
  r = AndroidBitmap_unlockPixels(env, bitmap);
  CHECK(r == 0, "unlock %d", r);
}

// A fence that has signaled, from a GPU's render node, or -1.
static int signaled_fence(void) {
  int fence = -1;
  for (int i = 128; i < 136 && fence < 0; ++i) {
    char node[32];
    snprintf(node, sizeof(node), "/dev/dri/renderD%d", i);
    const int gpu = open(node, O_RDWR | O_CLOEXEC);
    if (gpu < 0)
      continue;
    struct drm_syncobj_create made = {.flags = DRM_SYNCOBJ_CREATE_SIGNALED};
    if (ioctl(gpu, DRM_IOCTL_SYNCOBJ_CREATE, &made) == 0) {
      struct drm_syncobj_handle out = {
          .handle = made.handle,
          .flags = DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE,
          .fd = -1};
      if (ioctl(gpu, DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD, &out) == 0)
        fence = out.fd;
    }
    close(gpu);
  }
  return fence;
}

// libsync on real fences: two merged are one, which has signaled and says so.
static void fences(void) {
  const char* name = "sync";
  AImageDecoder* d = NULL;
  const int a = signaled_fence(), b = signaled_fence();
  CHECK(a >= 0 && b >= 0, "no fence from a render node");
  const int both = sync_merge("both", a, b);
  CHECK(both >= 0 && both != a && both != b, "merge %d", both);
  struct sync_file_info* info = sync_file_info(both);
  CHECK(info != NULL, "no info");
  CHECK(info->status == 1 && info->num_fences >= 1, "status %d of %u",
        info->status, info->num_fences);
  const struct sync_fence_info* f =
      (const struct sync_fence_info*)(uintptr_t)info->sync_fence_info;
  CHECK(strcmp(info->name, "both") == 0 && f[0].status == 1,
        "name %.32s, fence %d", info->name, f[0].status);
  sync_file_info_free(info);
  // Not a fence, and one end of a pipe nothing is written to.
  int p[2];
  CHECK(pipe(p) == 0, "pipe");
  CHECK(sync_merge("none", p[0], a) == -1 && sync_file_info(p[0]) == NULL,
        "a pipe is taken for a fence");
  close(p[0]);
  close(p[1]);
  close(both);
  close(b);
  close(a);
  LOG("%s ok", name);
}

// No DRM scheme: none is supported, none can be made, and a call without one
// is refused.
static void drm(void) {
  const char* name = "drm";
  AImageDecoder* d = NULL;
  const uint8_t uuid[16] = {0xed, 0xef, 0x8b, 0xa9, 0x79, 0xd6, 0x4a, 0xce,
                            0xa3, 0xc8, 0x27, 0xdc, 0xd5, 0x1d, 0x21, 0xed};
  CHECK(!AMediaDrm_isCryptoSchemeSupported(uuid, "video/mp4"), "supported");
  CHECK(AMediaDrm_createByUUID(uuid) == NULL, "made one");
  CHECK(!AMediaCrypto_isCryptoSchemeSupported(uuid) &&
            !AMediaCrypto_requiresSecureDecoderComponent("video/mp4") &&
            AMediaCrypto_new(uuid, NULL, 0) == NULL,
        "crypto");
  AMediaDrmSessionId session;
  CHECK(AMediaDrm_openSession(NULL, &session) == AMEDIA_ERROR_INVALID_OBJECT,
        "a session on nothing");
  AMediaDrm_release(NULL);
  AMediaCrypto_delete(NULL);
  LOG("%s ok", name);
}

JNIEXPORT void JNICALL Java_com_acl_ndkcalls_Main_run(JNIEnv* env,
                                                      jclass c,
                                                      jbyteArray png,
                                                      jbyteArray jpeg,
                                                      jstring file) {
  (void)c;
  jbyte* a = (*env)->GetByteArrayElements(env, png, NULL);
  jbyte* b = (*env)->GetByteArrayElements(env, jpeg, NULL);
  const char* path = (*env)->GetStringUTFChars(env, file, NULL);
  struct pictures p = {(const uint8_t*)a, (const uint8_t*)b,
                       (size_t)(*env)->GetArrayLength(env, png),
                       (size_t)(*env)->GetArrayLength(env, jpeg), path};
  pthread_t t;
  if (pthread_create(&t, NULL, picture_thread, &p) == 0)
    pthread_join(t, NULL);
  // And on one of Java's.
  header(p.png, p.png_size);
  rate();
  fences();
  drm();
  (*env)->ReleaseStringUTFChars(env, file, path);
  (*env)->ReleaseByteArrayElements(env, jpeg, b, JNI_ABORT);
  (*env)->ReleaseByteArrayElements(env, png, a, JNI_ABORT);
}

JNIEXPORT jint JNICALL Java_com_acl_ndkcalls_Main_many(JNIEnv* env,
                                                       jclass c,
                                                       jint i0,
                                                       jint i1,
                                                       jint i2,
                                                       jint i3,
                                                       jint i4,
                                                       jint i5,
                                                       jint i6,
                                                       jint i7,
                                                       jint i8,
                                                       jint i9,
                                                       jint i10,
                                                       jint i11,
                                                       jint i12,
                                                       jint i13,
                                                       jint i14,
                                                       jint i15,
                                                       jint i16,
                                                       jint i17,
                                                       jint i18,
                                                       jint i19,
                                                       jint i20,
                                                       jint i21,
                                                       jint i22,
                                                       jint i23,
                                                       jint i24,
                                                       jint i25,
                                                       jint i26,
                                                       jint i27,
                                                       jint i28,
                                                       jint i29,
                                                       jint i30,
                                                       jint i31,
                                                       jint i32,
                                                       jint i33,
                                                       jint i34,
                                                       jint i35,
                                                       jint i36,
                                                       jint i37,
                                                       jint i38,
                                                       jint i39,
                                                       jlong l0,
                                                       jlong l1,
                                                       jlong l2,
                                                       jlong l3,
                                                       jlong l4,
                                                       jlong l5,
                                                       jlong l6,
                                                       jlong l7,
                                                       jlong l8,
                                                       jlong l9,
                                                       jlong l10,
                                                       jlong l11,
                                                       jlong l12,
                                                       jlong l13,
                                                       jlong l14,
                                                       jlong l15,
                                                       jlong l16,
                                                       jlong l17,
                                                       jlong l18,
                                                       jlong l19,
                                                       jfloat f0,
                                                       jfloat f1,
                                                       jfloat f2,
                                                       jfloat f3,
                                                       jfloat f4,
                                                       jfloat f5,
                                                       jfloat f6,
                                                       jfloat f7,
                                                       jfloat f8,
                                                       jfloat f9,
                                                       jfloat f10,
                                                       jfloat f11,
                                                       jbyteArray last) {
  (void)c;
  const jint i[] = {i0,  i1,  i2,  i3,  i4,  i5,  i6,  i7,  i8,  i9,
                    i10, i11, i12, i13, i14, i15, i16, i17, i18, i19,
                    i20, i21, i22, i23, i24, i25, i26, i27, i28, i29,
                    i30, i31, i32, i33, i34, i35, i36, i37, i38, i39};
  const jlong l[] = {l0,  l1,  l2,  l3,  l4,  l5,  l6,  l7,  l8,  l9,
                     l10, l11, l12, l13, l14, l15, l16, l17, l18, l19};
  const jfloat f[] = {f0, f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11};
  for (int k = 0; k < 40; ++k)
    if (i[k] != k)
      return k;
  for (int k = 0; k < 20; ++k)
    if (l[k] != (jlong)k << 33)
      return 40 + k;
  for (int k = 0; k < 12; ++k)
    if (f[k] != (float)k + 0.5f)
      return 60 + k;
  return (*env)->GetArrayLength(env, last) == 7 ? -1 : 72;
}

JNIEXPORT jint JNICALL Java_com_acl_ndkcalls_Main_00024Odd_answer(JNIEnv* env,
                                                                  jclass c) {
  (void)env;
  (void)c;
  return 42;
}

// Mapped, with a page before it that cannot be read: whoever frees it crashes.
JNIEXPORT jint JNICALL Java_com_acl_ndkcalls_Main_signalStack(JNIEnv* env,
                                                              jclass c) {
  (void)env;
  (void)c;
  enum { GUARD = 4096, SIZE = 64 * 1024 };
  char* p =
      mmap(NULL, GUARD + SIZE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED || mprotect(p + GUARD, SIZE, PROT_READ | PROT_WRITE) != 0)
    return -1;
  const stack_t s = {.ss_sp = p + GUARD, .ss_size = SIZE};
  return sigaltstack(&s, NULL) == 0 ? gettid() : -1;
}

// A handler of the app's own, as a sampler or a collector has one: it keeps
// errno, says which thread it ran on, and answers.
static sem_t g_answered;
static volatile int g_handler_tid;
static void on_signal(int sig, siginfo_t* info, void* context) {
  const int kept = errno;
  (void)context;
  if (sig == SIGUSR2 && info != NULL && info->si_pid == getpid())
    g_handler_tid = gettid();
  sem_post(&g_answered);
  errno = kept;
}

// Signals the thread and waits for its handler. 0, or what was wrong.
JNIEXPORT jint JNICALL Java_com_acl_ndkcalls_Main_signalThread(JNIEnv* env,
                                                               jclass c,
                                                               jint tid) {
  (void)env;
  (void)c;
  struct sigaction act = {0}, was = {0};
  act.sa_sigaction = on_signal;
  act.sa_flags = SA_SIGINFO | SA_RESTART;
  sigaddset(&act.sa_mask, SIGUSR1);
  sem_init(&g_answered, 0, 0);
  g_handler_tid = 0;
  if (sigaction(SIGUSR2, &act, NULL) != 0)
    return 1;
  // Asked for, the handler is the app's as it was given.
  if (sigaction(SIGUSR2, NULL, &was) != 0 || was.sa_sigaction != on_signal ||
      (was.sa_flags & (SA_SIGINFO | SA_RESTART)) != (SA_SIGINFO | SA_RESTART) ||
      !sigismember(&was.sa_mask, SIGUSR1))
    return 2;
  if (syscall(SYS_tgkill, getpid(), tid, SIGUSR2) != 0)
    return 3;
  struct timespec until;
  clock_gettime(CLOCK_REALTIME, &until);
  until.tv_sec += 5;
  while (sem_timedwait(&g_answered, &until) != 0)
    if (errno != EINTR)
      return 4;
  if (g_handler_tid != tid)
    return 5;
  // signal() gives the handler there was, and the default is the kernel's.
  if ((void*)signal(SIGUSR2, SIG_DFL) != (void*)on_signal)
    return 6;
  if (sigaction(SIGUSR2, NULL, &was) != 0 || was.sa_handler != SIG_DFL)
    return 7;
  errno = 0;
  if (sigaction(SIGKILL, &act, NULL) != -1 || errno != EINVAL)
    return 8;
  // A crash reporter's handler is taken, and a4l's stays in its place.
  if (sigaction(SIGSEGV, &act, NULL) != 0 ||
      sigaction(SIGSEGV, NULL, &was) != 0 || was.sa_sigaction == on_signal ||
      was.sa_handler == SIG_DFL)
    return 9;
  return 0;
}

// How many times this library was set up. Its JNI_OnLoad makes a class whose
// static initializer loads the library again and calls a native of it.
static int onloads;

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void* reserved) {
  (void)reserved;
  JNIEnv* env = NULL;
  ++onloads;
  if ((*vm)->GetEnv(vm, (void**)&env, JNI_VERSION_1_6) != JNI_OK)
    return JNI_ERR;
  if (onloads == 1) {
    jclass nested = (*env)->FindClass(env, "com/acl/ndkcalls/Nested");
    if (nested != NULL)
      (*env)->GetStaticFieldID(env, nested, "seen", "I");  // initializes it
    (*env)->ExceptionClear(env);
  }
  return JNI_VERSION_1_6;
}

JNIEXPORT jint JNICALL Java_com_acl_ndkcalls_Nested_loads(JNIEnv* env,
                                                          jclass cls) {
  (void)env;
  (void)cls;
  return onloads;
}

JNIEXPORT jint JNICALL Java_com_acl_ndkcalls_Main_nativeTid(JNIEnv* env,
                                                            jclass c) {
  (void)env;
  (void)c;
  return gettid();
}

JNIEXPORT jint JNICALL Java_com_acl_ndkcalls_Main_sharedMemory(JNIEnv* env,
                                                               jclass c,
                                                               jobject m) {
  (void)c;
  const int fd = ASharedMemory_dupFromJava(env, m);
  if (fd < 0)
    return -1;
  const jint size = (jint)ASharedMemory_getSize(fd);
  char* p = mmap(NULL, 100, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  close(fd);
  if (p != MAP_FAILED) {
    p[0] = 42;
    munmap(p, 100);
  }
  return size;
}

// A system library by its path on a device is the one its name gives.
JNIEXPORT jboolean JNICALL Java_com_acl_ndkcalls_Main_systemLibrary(JNIEnv* env,
                                                                    jclass c) {
  (void)env;
  (void)c;
  void* byName = dlopen("libnativewindow.so", RTLD_NOW);
  return byName != NULL &&
         dlopen("/system/lib64/libnativewindow.so", RTLD_NOW) == byName &&
         dlopen("/system/lib64/libnotthere.so", RTLD_NOW) == NULL &&
         dlopen("/system/lib64/../libnativewindow.so", RTLD_NOW) == NULL;
}

// Leaves the process in a directory that is gone: getcwd fails from here on.
// zlib's inflate from an app's own code, into the middle of a guarded buffer:
// the bytes are right, and nothing is written before the output, after the
// space given, or between the last byte produced and the end of that space.
// zlib promises the first two. The third is what java.util.zip promises, and
// a4l's libz keeps it for native callers as well (the chunk inflate runs into
// a scratch buffer). Returns 0, or the number of the check that failed; `mbps`
// gets the rate of twenty whole inflates.
JNIEXPORT jint JNICALL
Java_com_acl_ndkcalls_Main_inflateBounds(JNIEnv* env,
                                         jclass c,
                                         jintArray mbps) {
  (void)c;
  enum { kLen = 3 << 20, kGuard = 4096, kSlack = 70000 };
  unsigned char* plain = malloc(kLen);
  uLongf packed_len = compressBound(kLen);
  unsigned char* packed = malloc(packed_len);
  unsigned char* out = malloc(kGuard + kLen + kSlack + kGuard);
  int bad = 0;
  if (plain == NULL || packed == NULL || out == NULL) {
    bad = 1;
    goto done;
  }
  // Text-like: runs, repeats at many distances, and some noise.
  unsigned seed = 12345;
  for (int i = 0; i < kLen; ++i) {
    seed = seed * 1103515245u + 12345u;
    const unsigned r = seed >> 16;
    plain[i] = (r & 7) == 0          ? (unsigned char)r
               : i > 5000 && (r & 3) ? plain[i - 1 - (r % 4096)]
                                     : (unsigned char)('a' + (i % 23));
  }
  if (compress2(packed, &packed_len, plain, kLen, 6) != Z_OK) {
    bad = 2;
    goto done;
  }
  // In pieces of sizes that are not round, with more space than is used at
  // the end, then in one call.
  static const unsigned kPiece[] = {1, 7, 100, 4097, 65536, 1000003};
  for (int mode = 0; mode < 2 && bad == 0; ++mode) {
    memset(out, 0xA5, kGuard + kLen + kSlack + kGuard);
    z_stream z;
    memset(&z, 0, sizeof(z));
    if (inflateInit(&z) != Z_OK) {
      bad = 3;
      break;
    }
    z.next_in = packed;
    z.avail_in = (uInt)packed_len;
    unsigned char* at = out + kGuard;
    size_t left = kLen + kSlack;
    int r = Z_OK;
    for (int n = 0; r == Z_OK; ++n) {
      const size_t give =
          mode == 1 ? left : (kPiece[n % 6] < left ? kPiece[n % 6] : left);
      z.next_out = at;
      z.avail_out = (uInt)give;
      r = inflate(&z, Z_NO_FLUSH);
      const size_t made = give - z.avail_out;
      // What this call left alone, inside the space it was given.
      for (size_t i = made; i < give && i < made + 512; ++i) {
        if (at[i] != 0xA5)
          bad = 4;
      }
      at += made;
      left -= made;
      if (give == 0)
        break;
    }
    inflateEnd(&z);
    if (r != Z_STREAM_END || (size_t)(at - (out + kGuard)) != kLen)
      bad = bad != 0 ? bad : 5;
    else if (memcmp(out + kGuard, plain, kLen) != 0)
      bad = bad != 0 ? bad : 6;
    for (size_t i = 0; i < kGuard; ++i) {
      if (out[i] != 0xA5 || out[kGuard + kLen + kSlack + i] != 0xA5)
        bad = bad != 0 ? bad : 7;
    }
    for (size_t i = 0; i < kSlack; ++i) {
      if (out[kGuard + kLen + i] != 0xA5)
        bad = bad != 0 ? bad : 8;
    }
  }
  if (bad == 0) {
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int i = 0; i < 20; ++i) {
      uLongf n = kLen;
      if (uncompress(out + kGuard, &n, packed, packed_len) != Z_OK || n != kLen)
        bad = 9;
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    const double s = (double)(t1.tv_sec - t0.tv_sec) +
                     (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    jint rate = s > 0 ? (jint)(20.0 * kLen / 1e6 / s) : 0;
    (*env)->SetIntArrayRegion(env, mbps, 0, 1, &rate);
  }
done:
  free(plain);
  free(packed);
  free(out);
  return bad;
}

JNIEXPORT jboolean JNICALL
Java_com_acl_ndkcalls_Main_loseDirectory(JNIEnv* env, jclass c, jstring in) {
  (void)c;
  char dir[512];
  const char* s = (*env)->GetStringUTFChars(env, in, NULL);
  snprintf(dir, sizeof(dir), "%s/goneXXXXXX", s);
  (*env)->ReleaseStringUTFChars(env, in, s);
  return mkdtemp(dir) != NULL && chdir(dir) == 0 && rmdir(dir) == 0 &&
         getcwd(dir, sizeof(dir)) == NULL;
}
