// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; the public EGL 1.4, OpenGL ES 2.0 and
// NDK android/native_window.h ABIs. No GPL-3.0 sources.
//
// The engine half of Main.java, in a library with the name of Flutter's. A
// thread of its own draws green to the view's window, and once it is given two
// ImageReaders' windows, blue to the first, and to the second a yellow band
// along the top with the rest clear.
#include <android/log.h>
#include <jni.h>
#include <pthread.h>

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
extern EGLBoolean eglChooseConfig(EGLDisplay,
                                  const EGLint*,
                                  EGLConfig*,
                                  EGLint,
                                  EGLint*);
extern EGLContext eglCreateContext(EGLDisplay,
                                   EGLConfig,
                                   EGLContext,
                                   const EGLint*);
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
extern void glViewport(int, int, int, int);
extern void glEnable(unsigned int);
extern void glDisable(unsigned int);
extern void glScissor(int, int, int, int);
extern void glClearColor(float, float, float, float);
extern void glClear(unsigned int);

static EGLDisplay g_display;
static ANativeWindow* g_window;
static ANativeWindow* volatile g_back;
static ANativeWindow* volatile g_over;

static void say(const char* what) {
  __android_log_print(ANDROID_LOG_INFO, "acl", "PLATFORMVIEW: %s", what);
}
static void* failed(const char* step) {
  __android_log_print(ANDROID_LOG_INFO, "acl",
                      "PLATFORMVIEW: FAILED at %s (error 0x%x)", step,
                      eglGetError());
  return 0;
}

static void* ask(void* unused) {
  (void)unused;
  g_display = eglGetDisplay(0);
  return 0;
}

static void fill(int w, int h, float r, float g, float b, float a) {
  glDisable(0x0C11);  // GL_SCISSOR_TEST
  glViewport(0, 0, w, h);
  glClearColor(r, g, b, a);
  glClear(0x4000);  // GL_COLOR_BUFFER_BIT
}

static void* render(void* unused) {
  (void)unused;
  const EGLint attribs[] = {0x3040, 4, 0x3033, 4, 0x3024, 8, 0x3023, 8,
                            0x3022, 8, 0x3021, 8, 0x3038};
  const EGLint version[] = {0x3098, 2, 0x3038};
  EGLConfig cfg = 0;
  EGLint n = 0;
  EGLDisplay d = g_display;
  if (d == 0 || !eglInitialize(d, 0, 0))
    return failed("eglInitialize");
  if (!eglChooseConfig(d, attribs, &cfg, 1, &n) || n < 1)
    return failed("eglChooseConfig");
  EGLContext ctx = eglCreateContext(d, cfg, 0, version);
  EGLSurface s = eglCreateWindowSurface(d, cfg, g_window, 0);
  if (ctx == 0 || s == 0 || !eglMakeCurrent(d, s, s, ctx))
    return failed("the view's window");
  int w = ANativeWindow_getWidth(g_window);
  int h = ANativeWindow_getHeight(g_window);
  while (g_back == 0) {
    fill(w, h, 0x20 / 255.0f, 0xC0 / 255.0f, 0x20 / 255.0f, 1);
    if (!eglSwapBuffers(d, s))
      return failed("eglSwapBuffers on the view");
    usleep(16000);
  }
  // As Flutter does when a platform view comes up.
  eglMakeCurrent(d, 0, 0, 0);
  eglDestroySurface(d, s);
  EGLSurface back = eglCreateWindowSurface(d, cfg, g_back, 0);
  EGLSurface over = eglCreateWindowSurface(d, cfg, g_over, 0);
  if (back == 0 || over == 0 || back == over)
    return failed("the ImageReaders' windows");
  w = ANativeWindow_getWidth(g_back);
  h = ANativeWindow_getHeight(g_back);
  for (int frame = 1; frame <= 600; ++frame) {
    if (!eglMakeCurrent(d, back, back, ctx))
      return failed("eglMakeCurrent on the first reader");
    fill(w, h, 0x20 / 255.0f, 0x20 / 255.0f, 0xC0 / 255.0f, 1);
    if (!eglSwapBuffers(d, back))
      return failed("eglSwapBuffers on the first reader");
    if (!eglMakeCurrent(d, over, over, ctx))
      return failed("eglMakeCurrent on the second reader");
    fill(w, h, 0, 0, 0, 0);
    glEnable(0x0C11);
    glScissor(0, h - h / 2, w, h / 2);  // GL's y runs up: this is the top
    glClearColor(0xE0 / 255.0f, 0xE0 / 255.0f, 0x20 / 255.0f, 1);
    glClear(0x4000);
    if (!eglSwapBuffers(d, over))
      return failed("eglSwapBuffers on the second reader");
    if (frame == 120)
      say("120 frames into the readers");
    usleep(16000);
  }
  eglMakeCurrent(d, 0, 0, 0);
  return 0;
}

JNIEXPORT void JNICALL Java_com_acl_platformview_Main_early(JNIEnv* env,
                                                            jclass c) {
  (void)env, (void)c;
  pthread_t t;
  if (pthread_create(&t, 0, ask, 0) == 0)
    pthread_join(t, 0);
}
JNIEXPORT void JNICALL Java_com_acl_platformview_Main_start(JNIEnv* env,
                                                            jclass c,
                                                            jobject surface) {
  (void)c;
  g_window = ANativeWindow_fromSurface(env, surface);
  pthread_t t;
  if (pthread_create(&t, 0, render, 0) == 0)
    pthread_detach(t);
}
JNIEXPORT void JNICALL Java_com_acl_platformview_Main_readers(JNIEnv* env,
                                                              jclass c,
                                                              jobject back,
                                                              jobject over) {
  (void)c;
  g_over = ANativeWindow_fromSurface(env, over);
  g_back = ANativeWindow_fromSurface(env, back);
}
