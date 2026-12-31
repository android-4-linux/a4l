// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; NDK docs (ANativeWindow_lock,
// ANativeWindow_unlockAndPost, ANativeWindow_setBuffersGeometry,
// ANativeWindow_Buffer). No GPL-3.0 sources.
//
// Draws four colors, one per quadrant, into a view's window with the CPU: a
// 320x180 picture in the format asked for.
#include <jni.h>
#include <stdint.h>

typedef struct ANativeWindow ANativeWindow;
typedef struct {
  int32_t width, height, stride, format;
  void* bits;
  uint32_t reserved[6];
} ANativeWindow_Buffer;
extern ANativeWindow* ANativeWindow_fromSurface(JNIEnv*, jobject);
extern void ANativeWindow_release(ANativeWindow*);
extern int32_t ANativeWindow_setBuffersGeometry(ANativeWindow*,
                                                int32_t,
                                                int32_t,
                                                int32_t);
extern int32_t ANativeWindow_lock(ANativeWindow*, ANativeWindow_Buffer*, void*);
extern int32_t ANativeWindow_unlockAndPost(ANativeWindow*);

enum { W = 320, H = 180 };
static const uint8_t kColors[4][3] = {{0xC0, 0x20, 0x20},
                                      {0x20, 0x20, 0xC0},
                                      {0x20, 0xC0, 0x20},
                                      {0xE0, 0xE0, 0xE0}};

static void fill(const ANativeWindow_Buffer* b, int y0, int y1, int first) {
  for (int y = y0; y < y1; ++y)
    for (int x = 0; x < W; ++x) {
      const int q = (y >= H / 2 ? 2 : 0) + (x >= W / 2 ? 1 : 0);
      const uint8_t* c = kColors[(q + first) & 3];
      if (b->format == 4) {
        ((uint16_t*)b->bits)[y * b->stride + x] =
            (uint16_t)((c[0] >> 3) << 11 | (c[1] >> 2) << 5 | c[2] >> 3);
      } else {
        uint8_t* p = (uint8_t*)b->bits + 4 * (y * b->stride + x);
        p[0] = c[0];
        p[1] = c[1];
        p[2] = c[2];
        p[3] = 0;  // the view is opaque all the same
      }
    }
}

// 0, or the step that failed. The top half is drawn into one buffer and the
// bottom half into the next: what a window held before is there at the next
// lock. Then enough pictures for every buffer to come round.
JNIEXPORT jint JNICALL Java_com_acl_cpuwin_Main_draw(JNIEnv* env,
                                                     jclass cls,
                                                     jobject surface,
                                                     jint format,
                                                     jint first) {
  (void)cls;
  ANativeWindow* w = ANativeWindow_fromSurface(env, surface);
  if (w == 0)
    return 1;
  if (ANativeWindow_setBuffersGeometry(w, W, H, format) != 0)
    return 2;
  ANativeWindow_Buffer b;
  for (int i = 0; i < 12; ++i) {
    if (ANativeWindow_lock(w, &b, 0) != 0)
      return 3;
    if (b.width != W || b.height != H || b.format != format || b.stride < W)
      return 4;
    if (i == 0 && ANativeWindow_lock(w, &b, 0) == 0)
      return 5;  // locked twice
    if (i < 2)
      fill(&b, i * H / 2, (i + 1) * H / 2, first);
    if (ANativeWindow_unlockAndPost(w) != 0)
      return 6;
  }
  if (ANativeWindow_unlockAndPost(w) == 0)
    return 7;  // posted twice
  ANativeWindow_release(w);
  return 0;
}

// What a lock says once the view has no surface.
JNIEXPORT jint JNICALL Java_com_acl_cpuwin_Main_lockAfter(JNIEnv* env,
                                                          jclass cls,
                                                          jlong window) {
  (void)env;
  (void)cls;
  ANativeWindow_Buffer b;
  return ANativeWindow_lock((ANativeWindow*)(intptr_t)window, &b, 0);
}
JNIEXPORT jlong JNICALL Java_com_acl_cpuwin_Main_window(JNIEnv* env,
                                                        jclass cls,
                                                        jobject surface) {
  (void)cls;
  return (jlong)(intptr_t)ANativeWindow_fromSurface(env, surface);
}
