// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; the public EGL 1.4 and OpenGL ES 2.0
// ABIs. No GPL-3.0 sources.
//
// The engine half of tests/fixtures/engine_loader: it links libEGL.so and
// libGLESv2.so and is opened by the loader with dlopen, never by the app's
// System.loadLibrary. On a thread of its own it gets the default display, makes
// a window surface for the view's window, and clears it green a few times,
// logging each step. Before each swap it sets the frame's presentation time
// through eglPresentationTimeANDROID, resolved by name, as Unity's frame pacer
// (Swappy) does: given null there, Swappy disabled itself and then faulted.
#include <android/log.h>
#include <pthread.h>

typedef void* EGLDisplay;
typedef void* EGLConfig;
typedef void* EGLContext;
typedef void* EGLSurface;
typedef int EGLint;
typedef unsigned int EGLBoolean;
typedef struct ANativeWindow ANativeWindow;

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
extern EGLBoolean eglSwapBuffers(EGLDisplay, EGLSurface);
extern void* eglGetProcAddress(const char*);
extern void glClearColor(float, float, float, float);
extern void glClear(unsigned int);

static ANativeWindow* g_window;

static void say(const char* what) {
  __android_log_print(ANDROID_LOG_INFO, "acl", "ENGINE: %s", what);
}

static void* run(void* arg) {
  (void)arg;
  EGLDisplay d = eglGetDisplay(0);
  if (d == 0 || !eglInitialize(d, 0, 0)) {
    say("no display");
    return 0;
  }
  say("display ok");
  const EGLint attrs[] = {0x3033, 0x0004, 0x3040, 0x0004, 0x3024, 8,
                          0x3023, 8,      0x3022, 8,      0x3038};
  EGLConfig cfg;
  EGLint n = 0;
  if (!eglChooseConfig(d, attrs, &cfg, 1, &n) || n < 1) {
    say("no config");
    return 0;
  }
  const EGLint ctx_attrs[] = {0x3098, 2, 0x3038};
  EGLContext c = eglCreateContext(d, cfg, 0, ctx_attrs);
  EGLSurface s = eglCreateWindowSurface(d, cfg, g_window, 0);
  if (c == 0 || s == 0) {
    say("no window surface");
    return 0;
  }
  say("window surface ok");
  if (!eglMakeCurrent(d, s, s, c)) {
    say("make current failed");
    return 0;
  }
  EGLBoolean (*presentation_time)(EGLDisplay, EGLSurface, long long) =
      (EGLBoolean (*)(EGLDisplay, EGLSurface, long long))eglGetProcAddress(
          "eglPresentationTimeANDROID");
  say(presentation_time != 0 ? "presentation time resolved"
                             : "presentation time not resolved");
  int swaps = 0;
  for (int i = 0; i < 10; ++i) {
    glClearColor(0.0f, 0.8f, 0.2f, 1.0f);
    glClear(0x4000);
    if (presentation_time != 0)
      presentation_time(d, s, (long long)i * 16666667);
    swaps += eglSwapBuffers(d, s) ? 1 : 0;
  }
  __android_log_print(ANDROID_LOG_INFO, "acl", "ENGINE: %d of 10 swaps", swaps);
  return 0;
}

int engine_start(ANativeWindow* window, int width, int height) {
  (void)width;
  (void)height;
  if (g_window != 0)
    return 1;
  g_window = window;
  pthread_t t;
  return pthread_create(&t, 0, run, 0) == 0;
}
