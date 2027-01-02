// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; the public EGL 1.4, OpenGL ES 2.0 and
// NDK android/native_window.h ABIs. No GPL-3.0 sources.
//
// The engine half of tests/fixtures/native_egl_under_views/Main.java: what a
// Flutter engine does with EGL when an app opens a Flutter screen from its own
// views. On a thread of its own it asks the default display for an offscreen
// (pbuffer) config and a window config, makes a 1x1 pbuffer current on a
// context of its own, then draws to a window surface made from the
// SurfaceView's ANativeWindow: green on the left, blue on the right, a light
// band along the bottom.
#include <android/log.h>
#include <jni.h>
#include <pthread.h>
#include <stdint.h>
#include <time.h>

typedef void* EGLDisplay;
typedef void* EGLConfig;
typedef void* EGLContext;
typedef void* EGLSurface;
typedef int EGLint;
typedef unsigned int EGLBoolean;
typedef struct ANativeWindow ANativeWindow;

extern int usleep(unsigned);

extern ANativeWindow* ANativeWindow_fromSurface(JNIEnv*, jobject);
extern int ANativeWindow_getWidth(ANativeWindow*);
extern int ANativeWindow_getHeight(ANativeWindow*);
extern EGLDisplay eglGetDisplay(void*);
extern EGLBoolean eglInitialize(EGLDisplay, EGLint*, EGLint*);
extern EGLBoolean eglTerminate(EGLDisplay);
extern EGLBoolean eglChooseConfig(EGLDisplay,
                                  const EGLint*,
                                  EGLConfig*,
                                  EGLint,
                                  EGLint*);
extern EGLContext eglCreateContext(EGLDisplay,
                                   EGLConfig,
                                   EGLContext,
                                   const EGLint*);
extern EGLSurface eglCreatePbufferSurface(EGLDisplay, EGLConfig, const EGLint*);
extern EGLSurface eglCreateWindowSurface(EGLDisplay,
                                         EGLConfig,
                                         void*,
                                         const EGLint*);
extern EGLBoolean eglMakeCurrent(EGLDisplay,
                                 EGLSurface,
                                 EGLSurface,
                                 EGLContext);
extern EGLBoolean eglDestroySurface(EGLDisplay, EGLSurface);
extern EGLBoolean eglSwapBuffers(EGLDisplay, EGLSurface);
extern EGLint eglGetError(void);
extern void* eglGetProcAddress(const char*);
extern void glViewport(int, int, int, int);
extern void glEnable(unsigned int);
extern void glScissor(int, int, int, int);
extern void glClearColor(float, float, float, float);
extern void glClear(unsigned int);

enum {
  kEglNone = 0x3038,
  kEglSurfaceType = 0x3033,
  kEglPbufferBit = 0x0001,
  kEglWindowBit = 0x0004,
  kEglRenderableType = 0x3040,
  kEglOpenGlEs2Bit = 0x0004,
  kEglRedSize = 0x3024,
  kEglGreenSize = 0x3023,
  kEglBlueSize = 0x3022,
  kEglRecordableAndroid = 0x3142,  // Android's own: no desktop EGL knows it
  kEglWidth = 0x3057,
  kEglHeight = 0x3056,
  kEglContextClientVersion = 0x3098,
  kGlScissorTest = 0x0C11,
  kGlColorBufferBit = 0x4000,
};

static pthread_t g_thread;
static volatile int g_running;
static ANativeWindow* g_window;
static ANativeWindow* g_reader;  // an ImageReader's
static ANativeWindow* g_texture;
static int g_width, g_height;

static void say(const char* what) {
  __android_log_print(ANDROID_LOG_INFO, "acl", "NATIVEEGL: %s", what);
}

// EGL_KHR_debug: the driver reports an EGL error to the app's callback, on
// the thread whose call failed. The callback is the app's own code, so it runs
// on the app's thread pointer: here it reads a key of its own through bionic's
// pthread_getspecific, as Chromium's WebView logging does. Run on the GL
// library's thread pointer instead, that call faulted.
typedef void (
    *EglDebugProc)(unsigned, const char*, EGLint, void*, void*, const char*);
static pthread_key_t g_debug_key;
static volatile int g_debug_calls;
static volatile int g_debug_key_read;

static void debug_callback(unsigned error,
                           const char* command,
                           EGLint type,
                           void* thread_label,
                           void* object_label,
                           const char* message) {
  (void)error, (void)command, (void)type, (void)thread_label,
      (void)object_label, (void)message;
  ++g_debug_calls;
  if (pthread_getspecific(g_debug_key) == &g_debug_key)
    g_debug_key_read = 1;
}

static void* failed(const char* step) {
  __android_log_print(ANDROID_LOG_INFO, "acl",
                      "NATIVEEGL: FAILED at %s (error 0x%x)", step,
                      eglGetError());
  return 0;
}

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

// A second thread of the engine's that only waits, in bionic's own code: what a
// thread dump finds on most of a game's threads (#653).
static void* idle(void* unused) {
  (void)unused;
  while (g_running)
    usleep(50 * 1000);
  return 0;
}

// The display an engine asked for while its Activity was made, before the
// window was open; 0 where it had not.
static EGLDisplay g_early;

static void* ask_early(void* unused) {
  (void)unused;
  g_early = eglGetDisplay(0);
  return 0;
}

static void* render(void* unused) {
  (void)unused;
  EGLDisplay d = g_early != 0 ? g_early : eglGetDisplay(0);
  if (d == 0)
    return failed("eglGetDisplay");
  if (!eglInitialize(d, 0, 0))
    return failed("eglInitialize");
  // Another library of the app's on the same display: it initializes it, and
  // terminates it when it is done. On Android a display counts those, and
  // goes only when the last user lets go; the engine's display stays up.
  if (!eglInitialize(d, 0, 0) || !eglTerminate(d))
    return failed("a second user's eglInitialize and eglTerminate");
  say("another user let go of the display");

  // An EGL error, reported to the app's debug callback where the driver has
  // EGL_KHR_debug.
  EGLBoolean (*debug_control)(EglDebugProc, const intptr_t*) =
      (EGLBoolean (*)(EglDebugProc, const intptr_t*))eglGetProcAddress(
          "eglDebugMessageControlKHR");
  if (debug_control != 0) {
    pthread_key_create(&g_debug_key, 0);
    pthread_setspecific(g_debug_key, &g_debug_key);
    debug_control(debug_callback, 0);
    eglMakeCurrent(d, (EGLSurface)1, (EGLSurface)1, (EGLContext)1);  // fails
    debug_control(0, 0);
    if (g_debug_calls > 0 && g_debug_key_read)
      say("debug callback ran on the app's thread");
    else if (g_debug_calls > 0)
      say("debug callback ran without the app's thread-local storage");
    else
      say("debug callback not called");
  } else {
    say("debug callback not tested: no EGL_KHR_debug");
  }

  // The offscreen surface an engine keeps a context current on while it has
  // no window.
  const EGLint offscreen[] = {kEglRenderableType,
                              kEglOpenGlEs2Bit,
                              kEglSurfaceType,
                              kEglPbufferBit,
                              kEglRedSize,
                              8,
                              kEglGreenSize,
                              8,
                              kEglBlueSize,
                              8,
                              kEglNone};
  const EGLint onscreen[] = {kEglRenderableType,
                             kEglOpenGlEs2Bit,
                             kEglSurfaceType,
                             kEglWindowBit,
                             kEglRecordableAndroid,
                             1,
                             kEglRedSize,
                             8,
                             kEglGreenSize,
                             8,
                             kEglBlueSize,
                             8,
                             kEglNone};
  const EGLint version[] = {kEglContextClientVersion, 2, kEglNone};
  const EGLint one_by_one[] = {kEglWidth, 1, kEglHeight, 1, kEglNone};
  EGLConfig off_cfg = 0, on_cfg = 0;
  EGLint n = 0;
  if (!eglChooseConfig(d, offscreen, &off_cfg, 1, &n) || n < 1)
    return failed("eglChooseConfig for a pbuffer");
  if (!eglChooseConfig(d, onscreen, &on_cfg, 1, &n) || n < 1)
    return failed("eglChooseConfig for a window");
  EGLContext off_ctx = eglCreateContext(d, off_cfg, 0, version);
  if (off_ctx == 0)
    return failed("eglCreateContext for the pbuffer");
  EGLSurface pbuffer = eglCreatePbufferSurface(d, off_cfg, one_by_one);
  if (pbuffer == 0)
    return failed("eglCreatePbufferSurface");
  if (!eglMakeCurrent(d, pbuffer, pbuffer, off_ctx))
    return failed("eglMakeCurrent on the pbuffer");
  say("pbuffer current");

  EGLContext ctx = eglCreateContext(d, on_cfg, off_ctx, version);
  if (ctx == 0)
    return failed("eglCreateContext for the window");
  EGLSurface s = eglCreateWindowSurface(d, on_cfg, g_window, 0);
  if (s == 0)
    return failed("eglCreateWindowSurface");
  if (!eglMakeCurrent(d, s, s, ctx))
    return failed("eglMakeCurrent on the window");
  say("window surface made");

  // An engine makes its window surface again when the view is given its
  // size: it unbinds, destroys the one it has and makes another, which the
  // driver is free to give the handle the first one had.
  for (int round = 0; round < 8; ++round) {
    eglMakeCurrent(d, 0, 0, 0);
    if (!eglDestroySurface(d, s))
      return failed("eglDestroySurface");
    s = eglCreateWindowSurface(d, on_cfg, g_window, 0);
    if (s == 0)
      return failed("eglCreateWindowSurface, again");
    if (!eglMakeCurrent(d, s, s, ctx))
      return failed("eglMakeCurrent on the window made again");
  }
  say("window surface made again 8 times");

  // With another surface made in between, which the driver may give the handle
  // the window's had: it is the engine's still once the window is made again.
  for (int round = 0; round < 8; ++round) {
    eglMakeCurrent(d, 0, 0, 0);
    if (!eglDestroySurface(d, s))
      return failed("eglDestroySurface");
    EGLSurface other = eglCreatePbufferSurface(d, off_cfg, one_by_one);
    if (other == 0)
      return failed("eglCreatePbufferSurface between two windows");
    s = eglCreateWindowSurface(d, on_cfg, g_window, 0);
    if (s == 0)
      return failed("eglCreateWindowSurface after a pbuffer");
    if (!eglMakeCurrent(d, other, other, off_ctx))
      return failed("eglMakeCurrent on the pbuffer made between two windows");
    eglMakeCurrent(d, 0, 0, 0);
    eglDestroySurface(d, other);
    if (!eglMakeCurrent(d, s, s, ctx))
      return failed("eglMakeCurrent on the window after a pbuffer");
  }
  say("a surface made between two windows kept");

  // A surface on an ImageReader's window, as Flutter makes while a platform
  // view is up. The window's stays the engine's.
  if (g_reader != 0) {
    if (ANativeWindow_getWidth(g_reader) != 64 ||
        ANativeWindow_getHeight(g_reader) != 48)
      return failed("the size of an ImageReader's window");
    EGLSurface image = eglCreateWindowSurface(d, on_cfg, g_reader, 0);
    if (image == 0 || image == s)
      return failed("eglCreateWindowSurface on an ImageReader");
    if (!eglMakeCurrent(d, image, image, ctx) || !eglSwapBuffers(d, image))
      return failed("a frame into an ImageReader");
    if (!eglMakeCurrent(d, s, s, ctx))
      return failed("eglMakeCurrent on the window beside an ImageReader's");
    eglDestroySurface(d, image);
    say("drew into an ImageReader");
  }

  // And on a SurfaceTexture's, as a video player does for a TextureView. The
  // texture is told of the frame.
  if (g_texture != 0) {
    if (ANativeWindow_getWidth(g_texture) != 80 ||
        ANativeWindow_getHeight(g_texture) != 56)
      return failed("the size of a SurfaceTexture's window");
    EGLSurface image = eglCreateWindowSurface(d, on_cfg, g_texture, 0);
    if (image == 0 || image == s)
      return failed("eglCreateWindowSurface on a SurfaceTexture");
    if (!eglMakeCurrent(d, image, image, ctx))
      return failed("eglMakeCurrent on a SurfaceTexture's window");
    glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
    glClear(kGlColorBufferBit);
    if (!eglSwapBuffers(d, image))
      return failed("a frame into a SurfaceTexture");
    if (!eglMakeCurrent(d, s, s, ctx))
      return failed("eglMakeCurrent on the window beside a SurfaceTexture's");
    eglDestroySurface(d, image);
    say("drew into a SurfaceTexture");
  }

  const long start = now_ms();
  int frames = 0;
  while (g_running) {
    const int w = g_width, h = g_height;
    glViewport(0, 0, w, h);
    glEnable(kGlScissorTest);
    glScissor(0, 0, w / 2, h);
    glClearColor(0x20 / 255.0f, 0xC0 / 255.0f, 0x20 / 255.0f, 1.0f);
    glClear(kGlColorBufferBit);
    glScissor(w / 2, 0, w - w / 2, h);
    glClearColor(0x20 / 255.0f, 0x20 / 255.0f, 0xC0 / 255.0f, 1.0f);
    glClear(kGlColorBufferBit);
    glScissor(0, 0, w, h / 4);  // GL's y runs up: this is the bottom
    glClearColor(0xE0 / 255.0f, 0xE0 / 255.0f, 0xE0 / 255.0f, 1.0f);
    glClear(kGlColorBufferBit);
    if (!eglSwapBuffers(d, s))
      return failed("eglSwapBuffers");
    if (++frames == 120)
      __android_log_print(ANDROID_LOG_INFO, "acl",
                          "NATIVEEGL: 120 frames in %ld ms", now_ms() - start);
  }
  eglMakeCurrent(d, 0, 0, 0);
  say("render thread ended");
  return 0;
}

JNIEXPORT void JNICALL Java_com_acl_nativeegl_Main_early(JNIEnv* env,
                                                         jclass clazz) {
  (void)env;
  (void)clazz;
  pthread_t t;
  if (pthread_create(&t, 0, ask_early, 0) == 0)
    pthread_join(t, 0);
  say(g_early != 0 ? "asked for the display early" : "FAILED at early display");
}

JNIEXPORT jboolean JNICALL Java_com_acl_nativeegl_Main_start(JNIEnv* env,
                                                             jclass clazz,
                                                             jobject surface,
                                                             jobject reader,
                                                             jobject texture,
                                                             jint width,
                                                             jint height) {
  (void)clazz;
  if (g_running)
    return JNI_TRUE;
  g_window = ANativeWindow_fromSurface(env, surface);
  if (g_window == 0) {
    say("FAILED at ANativeWindow_fromSurface");
    return JNI_FALSE;
  }
  g_reader = ANativeWindow_fromSurface(env, reader);
  g_texture = ANativeWindow_fromSurface(env, texture);
  g_width = width;
  g_height = height;
  g_running = 1;
  if (pthread_create(&g_thread, 0, render, 0) != 0) {
    g_running = 0;
    say("FAILED at pthread_create");
    return JNI_FALSE;
  }
  pthread_t waiting;
  if (pthread_create(&waiting, 0, idle, 0) == 0)
    pthread_detach(waiting);
  return JNI_TRUE;
}

JNIEXPORT void JNICALL Java_com_acl_nativeegl_Main_stop(JNIEnv* env,
                                                        jclass clazz) {
  (void)env;
  (void)clazz;
  if (!g_running)
    return;
  g_running = 0;
  pthread_join(g_thread, 0);
}
