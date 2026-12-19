// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture (#571); the public EGL 1.4, OpenGL ES
// 2.0 and NDK android/native_window.h ABIs. No GPL-3.0 sources.
//
// The drawing half of Main.java: one color over the whole window, from a
// thread of its own, as fast as eglSwapBuffers lets it. The EGL surface is
// made again when the window has another size, as a browser's is.
#include <android/log.h>
#include <jni.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

typedef void *EGLDisplay, *EGLConfig, *EGLContext, *EGLSurface;
typedef int EGLint;
typedef struct ANativeWindow ANativeWindow;
extern ANativeWindow* ANativeWindow_fromSurface(JNIEnv*, jobject);
extern void ANativeWindow_release(ANativeWindow*);
extern int ANativeWindow_getWidth(ANativeWindow*);
extern int ANativeWindow_getHeight(ANativeWindow*);
extern EGLDisplay eglGetDisplay(void*);
extern unsigned eglInitialize(EGLDisplay, EGLint*, EGLint*);
extern unsigned eglChooseConfig(EGLDisplay,
                                const EGLint*,
                                EGLConfig*,
                                EGLint,
                                EGLint*);
extern EGLContext eglCreateContext(EGLDisplay,
                                   EGLConfig,
                                   EGLContext,
                                   const EGLint*);
extern unsigned eglDestroyContext(EGLDisplay, EGLContext);
static EGLSurface (*p_create_window_surface)(EGLDisplay,
                                             EGLConfig,
                                             void*,
                                             const EGLint*);
extern unsigned eglDestroySurface(EGLDisplay, EGLSurface);
extern unsigned eglMakeCurrent(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
static unsigned (*p_swap_buffers)(EGLDisplay, EGLSurface);
static unsigned (*p_swap_damage)(EGLDisplay, EGLSurface, const EGLint*, EGLint);
extern void* eglGetProcAddress(const char*);
extern unsigned eglGetConfigAttrib(EGLDisplay, EGLConfig, EGLint, EGLint*);
extern int __system_property_get(const char*, char*);
extern void glEnable(unsigned);
extern const char* eglQueryString(EGLDisplay, EGLint);
extern unsigned glCreateShader(unsigned);
extern void glShaderSource(unsigned, int, const char* const*, const int*);
extern void glCompileShader(unsigned);
extern unsigned glCreateProgram(void);
extern void glAttachShader(unsigned, unsigned);
extern void glLinkProgram(unsigned);
extern void glUseProgram(unsigned);
extern void glDrawArrays(unsigned, int, int);
extern void glFinish(void);
extern void glDeleteProgram(unsigned);
extern EGLint eglGetError(void);
extern void glViewport(int, int, int, int);
extern void glClearColor(float, float, float, float);
extern void glClear(unsigned);

#define SAY(...) \
  __android_log_print(ANDROID_LOG_INFO, "acl", "REMOTE: " __VA_ARGS__)

// A task for this thread's native looper, as Chromium posts its own: an fd with
// a callback. The thread runs a Java Looper, which has to see to it.
typedef struct ALooper ALooper;
extern ALooper* ALooper_prepare(int);
extern int ALooper_addFd(ALooper*,
                         int,
                         int,
                         int,
                         int (*)(int, int, void*),
                         void*);
static volatile int g_tasks;
static int ran(int fd, int events, void* data) {
  unsigned long long n;
  (void)events, (void)data;
  if (read(fd, &n, sizeof n) == sizeof n)
    __atomic_add_fetch(&g_tasks, 1, __ATOMIC_SEQ_CST);
  return 1;
}
JNIEXPORT void JNICALL
Java_com_acl_remotesurface_Main_00024Gpu_post(JNIEnv* env, jclass c) {
  (void)env, (void)c;
  ALooper_addFd(ALooper_prepare(0), eventfd(1, 0), -2, 1, ran, 0);
}
JNIEXPORT jint JNICALL
Java_com_acl_remotesurface_Main_00024Gpu_tasks(JNIEnv* env, jclass c) {
  (void)env, (void)c;
  return g_tasks;
}

// A filter such as a browser's sandbox puts on its process, here for the
// calling thread and those it starts: rseq(2), which bionic does not use, ends
// it.
JNIEXPORT jboolean JNICALL
Java_com_acl_remotesurface_Main_00024Gpu_sandbox(JNIEnv* env, jclass c) {
  (void)env, (void)c;
  struct sock_filter f[] = {
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_rseq, 0, 1),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)};
  struct sock_fprog p = {sizeof f / sizeof f[0], f};
  return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 &&
         prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &p, 0, 0) == 0;
}
JNIEXPORT jlong JNICALL
Java_com_acl_remotesurface_Main_00024Gpu_coreLimit(JNIEnv* env, jclass c) {
  struct rlimit r = {0, 0};
  (void)env, (void)c;
  return getrlimit(RLIMIT_CORE, &r) == 0 ? (jlong)r.rlim_cur : -1;
}

// A GL debug message, whose callback reads a value of its own thread's.
static pthread_key_t g_key;
static int g_told;
static void told(unsigned source,
                 unsigned type,
                 unsigned id,
                 unsigned severity,
                 int length,
                 const char* message,
                 const void* user) {
  (void)source, (void)type, (void)severity, (void)length, (void)message;
  if (id == 571)
    SAY("debug message: thread value=%d user=%d",
        pthread_getspecific(g_key) == &g_key, user == &g_told);
}
static void debug_message(void) {
  void (*callback)(void*, const void*);
  void (*insert)(unsigned, unsigned, unsigned, unsigned, int, const char*);
  *(void**)&callback = eglGetProcAddress("glDebugMessageCallbackKHR");
  *(void**)&insert = eglGetProcAddress("glDebugMessageInsertKHR");
  g_told = 1;
  if (callback == 0 || insert == 0) {
    SAY("FAILED: no GL_KHR_debug");
    return;
  }
  pthread_key_create(&g_key, 0);
  pthread_setspecific(g_key, &g_key);
  glEnable(0x92E0);  // GL_DEBUG_OUTPUT
  glEnable(0x8242);  // GL_DEBUG_OUTPUT_SYNCHRONOUS
  callback((void*)told, &g_told);
  // From the application, a marker, of high severity.
  insert(0x824A, 0x8268, 571, 0x9146, -1, "a4l");
}

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

// The app's store of compiled shaders, called while the driver compiles one. A
// new shader each run: the driver asks for it, and has it stored.
static int g_blobs, g_blobs_ok;
static void blob(void) {
  g_blobs++;
  g_blobs_ok += pthread_getspecific(g_key) == &g_key;
}
static void blob_set(const void* k, long kn, const void* v, long n) {
  (void)k, (void)kn, (void)v, (void)n;
  blob();
}
static long blob_get(const void* k, long kn, void* v, long n) {
  (void)k, (void)kn, (void)v, (void)n;
  blob();
  return 0;
}
static unsigned shader(unsigned type, const char* text) {
  const unsigned s = glCreateShader(type);
  glShaderSource(s, 1, &text, 0);
  glCompileShader(s);
  return s;
}
static void shader_store(EGLDisplay d) {
  void (*funcs)(EGLDisplay, void*, void*);
  *(void**)&funcs = eglGetProcAddress("eglSetBlobCacheFuncsANDROID");
  if (funcs == 0 ||
      strstr(eglQueryString(d, 0x3055), "EGL_ANDROID_blob_cache") == 0) {
    SAY("shader store: not offered");
    return;
  }
  funcs(d, (void*)blob_set, (void*)blob_get);
  char text[160];
  snprintf(text, sizeof text,
           "precision mediump float; void main() {"
           " gl_FragColor = vec4(fract(gl_FragCoord.x * %ld.0)); }",
           now_ms() % 99991);
  const unsigned p = glCreateProgram();
  glAttachShader(
      p, shader(0x8B31, "attribute vec4 a; void main() { gl_Position = a; }"));
  glAttachShader(p, shader(0x8B30, text));
  glLinkProgram(p);
  glUseProgram(p);
  glDrawArrays(4, 0, 3);
  glFinish();
  glUseProgram(0);
  glDeleteProgram(p);
  SAY("shader store: %s", g_blobs == 0            ? "not used"
                          : g_blobs == g_blobs_ok ? "ok"
                                                  : "another thread's value");
}

static pthread_t g_thread;
static volatile int g_running;
static int g_started;
static ANativeWindow* g_window;
static int g_color;

static void* render(void* unused) {
  (void)unused;
  const EGLint attribs[] = {0x3040, 4, 0x3033, 4, 0x3024, 8,
                            0x3023, 8, 0x3022, 8, 0x3038};
  const EGLint version[] = {0x3098, 2, 0x3038};
  EGLDisplay d = eglGetDisplay(0);
  EGLConfig cfg = 0;
  EGLint n = 0;
  if (!eglInitialize(d, 0, 0) || !eglChooseConfig(d, attribs, &cfg, 1, &n) ||
      n < 1) {
    SAY("FAILED at eglChooseConfig");
    return 0;
  }
  // By name, as Chromium resolves all of EGL.
  *(void**)&p_create_window_surface =
      eglGetProcAddress("eglCreateWindowSurface");
  *(void**)&p_swap_buffers = eglGetProcAddress("eglSwapBuffers");
  // The swap that names what changed, which an app has by name only.
  *(void**)&p_swap_damage = eglGetProcAddress("eglSwapBuffersWithDamageKHR");
  SAY("swap with damage offered=%d", p_swap_damage != 0);
  const char* (*query)(EGLDisplay, EGLint);
  *(void**)&query = eglGetProcAddress("eglQueryString");
  EGLint type = 0;
  eglGetConfigAttrib(d, cfg, 0x3033, &type);  // EGL_SURFACE_TYPE
  SAY("config for windows and pbuffers=%d", (type & 5) == 5);
  char egl[92] = "";  // PROP_VALUE_MAX
  __system_property_get("ro.hardware.egl", egl);
  SAY("surface control offered=%d",
      strstr(query(d, 0x3055), "EGL_ANDROID_native_fence_sync") != 0 ||
          strcmp(egl, "emulation") != 0);
  EGLContext ctx = eglCreateContext(d, cfg, 0, version);
  EGLSurface s = 0;
  int w = 0, h = 0, frames = 0;
  long longest = 0, start = now_ms();
  while (g_running) {
    const int nw = ANativeWindow_getWidth(g_window);
    const int nh = ANativeWindow_getHeight(g_window);
    if (nw != w || nh != h) {
      if (s != 0) {
        eglMakeCurrent(d, 0, 0, 0);
        eglDestroySurface(d, s);
      }
      w = nw;
      h = nh;
      s = p_create_window_surface(d, cfg, g_window, 0);
      if (s == 0 || !eglMakeCurrent(d, s, s, ctx)) {
        SAY("no window surface (0x%x)", (unsigned)eglGetError());
        break;
      }
      SAY("window %dx%d", w, h);
      frames = 0;
      start = now_ms();
    }
    if (!g_told)
      debug_message(), shader_store(d);
    glViewport(0, 0, w, h);
    glClearColor(((g_color >> 16) & 255) / 255.0f,
                 ((g_color >> 8) & 255) / 255.0f, (g_color & 255) / 255.0f,
                 1.0f);
    glClear(0x4000);
    const long before = now_ms();
    const EGLint all[4] = {0, 0, w, h};
    if (!(p_swap_damage != 0 ? p_swap_damage(d, s, all, 1)
                             : p_swap_buffers(d, s))) {
      SAY("FAILED at eglSwapBuffers (0x%x)", (unsigned)eglGetError());
      break;
    }
    const long took = now_ms() - before;
    if (took > longest)
      longest = took;
    if (++frames == 60)
      SAY("60 frames of %x in %ld ms", (unsigned)g_color, now_ms() - start);
  }
  eglMakeCurrent(d, 0, 0, 0);
  if (s != 0)
    eglDestroySurface(d, s);
  eglDestroyContext(d, ctx);
  SAY("drawing ended, longest swap %ld ms", longest);
  return 0;
}

JNIEXPORT void JNICALL
Java_com_acl_remotesurface_Main_00024Gpu_stop(JNIEnv* env, jclass c) {
  (void)env, (void)c;
  if (!g_started)
    return;
  g_running = 0;
  pthread_join(g_thread, 0);
  g_started = 0;
  ANativeWindow_release(g_window);
}

JNIEXPORT jboolean JNICALL
Java_com_acl_remotesurface_Main_00024Gpu_draw(JNIEnv* env,
                                              jclass c,
                                              jobject surface,
                                              jint color) {
  (void)c;
  g_window = ANativeWindow_fromSurface(env, surface);
  if (g_window == 0)
    return JNI_FALSE;
  g_color = color;
  g_running = 1;
  g_started = pthread_create(&g_thread, 0, render, 0) == 0;
  return g_started ? JNI_TRUE : JNI_FALSE;
}
