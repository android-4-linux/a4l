// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture, written to the NDK's
// android/native_activity.h, android/input.h and EGL/GLES 2 (Khronos) headers.
// No GPL-3.0 sources.
//
// A NativeActivity library with no Java of its own
// (run_native_activity_test.py). It draws the whole window red with EGL when
// its window is made, and green once a touch comes up its input queue, which it
// reads on the main thread's ALooper. Each step is logged with a "NATIVEACT:"
// prefix for the test to find.
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <android/input.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>

#define LOG(...) \
  __android_log_print(ANDROID_LOG_INFO, "nativeact", "NATIVEACT: " __VA_ARGS__)

static EGLDisplay g_dpy = EGL_NO_DISPLAY;
static EGLSurface g_surface = EGL_NO_SURFACE;
static EGLContext g_ctx = EGL_NO_CONTEXT;
static float g_r = 1.0f, g_g = 0.0f;

static void draw(void) {
  if (g_surface == EGL_NO_SURFACE)
    return;
  // Alpha 0, as a game may leave it: on Android the window is opaque all the
  // same, and what is behind it must not show.
  glClearColor(g_r, g_g, 0.0f, 0.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  eglSwapBuffers(g_dpy, g_surface);
}

static void window_created(ANativeActivity* a, ANativeWindow* window) {
  (void)a;
  g_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (g_dpy == EGL_NO_DISPLAY || !eglInitialize(g_dpy, 0, 0)) {
    LOG("FAILED eglInitialize");
    return;
  }
  const EGLint attrs[] = {EGL_RENDERABLE_TYPE,
                          EGL_OPENGL_ES2_BIT,
                          EGL_SURFACE_TYPE,
                          EGL_WINDOW_BIT,
                          EGL_RED_SIZE,
                          8,
                          EGL_GREEN_SIZE,
                          8,
                          EGL_BLUE_SIZE,
                          8,
                          EGL_ALPHA_SIZE,
                          8,
                          EGL_NONE};
  EGLConfig config;
  EGLint n = 0;
  if (!eglChooseConfig(g_dpy, attrs, &config, 1, &n) || n < 1) {
    LOG("FAILED eglChooseConfig");
    return;
  }
  const EGLint ctx_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
  g_ctx = eglCreateContext(g_dpy, config, EGL_NO_CONTEXT, ctx_attrs);
  g_surface = eglCreateWindowSurface(g_dpy, config, window, 0);
  if (g_ctx == EGL_NO_CONTEXT || g_surface == EGL_NO_SURFACE ||
      !eglMakeCurrent(g_dpy, g_surface, g_surface, g_ctx)) {
    LOG("FAILED window surface");
    return;
  }
  draw();
  LOG("window %dx%d drawn", ANativeWindow_getWidth(window),
      ANativeWindow_getHeight(window));
}

static void redraw_needed(ANativeActivity* a, ANativeWindow* window) {
  (void)a;
  (void)window;
  draw();
}

static int on_input(int fd, int events, void* data) {
  (void)fd;
  (void)events;
  AInputQueue* q = (AInputQueue*)data;
  AInputEvent* e = 0;
  while (AInputQueue_getEvent(q, &e) >= 0) {
    if (AInputQueue_preDispatchEvent(q, e))
      continue;
    int handled = 0;
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_MOTION) {
      const int action = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
      LOG("motion action=%d x=%.0f y=%.0f pointers=%zu", action,
          AMotionEvent_getX(e, 0), AMotionEvent_getY(e, 0),
          AMotionEvent_getPointerCount(e));
      if (action == AMOTION_EVENT_ACTION_UP) {
        g_r = 0.0f;
        g_g = 1.0f;
        draw();
        LOG("green");
      }
      handled = 1;
    } else if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
      LOG("key action=%d code=%d", AKeyEvent_getAction(e),
          AKeyEvent_getKeyCode(e));
      handled = 1;
    }
    AInputQueue_finishEvent(q, e, handled);
  }
  return 1;
}

static void queue_created(ANativeActivity* a, AInputQueue* q) {
  (void)a;
  ALooper* looper = ALooper_forThread();
  if (looper == 0)
    looper = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
  AInputQueue_attachLooper(q, looper, 1, on_input, q);
  LOG("input queue");
}

static void queue_destroyed(ANativeActivity* a, AInputQueue* q) {
  (void)a;
  AInputQueue_detachLooper(q);
}

static void on_start(ANativeActivity* a) {
  (void)a;
  LOG("start");
}
static void on_resume(ANativeActivity* a) {
  (void)a;
  LOG("resume");
}
static void focus(ANativeActivity* a, int has) {
  (void)a;
  LOG("focus %d", has);
}

void ANativeActivity_onCreate(ANativeActivity* a,
                              void* saved,
                              size_t saved_size) {
  (void)saved;
  a->callbacks->onStart = on_start;
  a->callbacks->onResume = on_resume;
  a->callbacks->onWindowFocusChanged = focus;
  a->callbacks->onNativeWindowCreated = window_created;
  a->callbacks->onNativeWindowRedrawNeeded = redraw_needed;
  a->callbacks->onInputQueueCreated = queue_created;
  a->callbacks->onInputQueueDestroyed = queue_destroyed;
  LOG("create sdk=%d saved=%zu internal=%s", a->sdkVersion, saved_size,
      a->internalDataPath != 0 ? "yes" : "no");
  // The main thread has its looper before any app code runs.
  LOG("looper at create %s", ALooper_forThread() != 0 ? "yes" : "no");
}
