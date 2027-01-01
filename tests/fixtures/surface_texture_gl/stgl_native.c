// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; the public EGL 1.4, OpenGL ES 2.0 and
// OES_EGL_image_external ABIs. No GPL-3.0 sources.
//
// The GL of tests/fixtures/surface_texture_gl/Main.java in native code: an app
// whose context native code makes current, and which calls
// SurfaceTexture.updateTexImage from Java on that thread. A browser's
// compositor does this.
#include <jni.h>
#include <pthread.h>

typedef void* EGLDisplay;
typedef void* EGLConfig;
typedef void* EGLContext;
typedef void* EGLSurface;
typedef int EGLint;
typedef unsigned int EGLBoolean;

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
extern EGLSurface eglCreatePbufferSurface(EGLDisplay, EGLConfig, const EGLint*);
extern EGLBoolean eglMakeCurrent(EGLDisplay,
                                 EGLSurface,
                                 EGLSurface,
                                 EGLContext);
extern EGLint eglGetError(void);
extern EGLBoolean eglSwapBuffers(EGLDisplay, EGLSurface);
extern unsigned glCreateShader(unsigned);
extern void glShaderSource(unsigned, int, const char* const*, const int*);
extern void glCompileShader(unsigned);
extern unsigned glCreateProgram(void);
extern void glAttachShader(unsigned, unsigned);
extern void glLinkProgram(unsigned);
extern void glGetProgramiv(unsigned, unsigned, int*);
extern int glGetAttribLocation(unsigned, const char*);
extern int glGetUniformLocation(unsigned, const char*);
extern void glGenTextures(int, unsigned*);
extern void glBindTexture(unsigned, unsigned);
extern void glTexParameteri(unsigned, unsigned, int);
extern void glViewport(int, int, int, int);
extern void glClearColor(float, float, float, float);
extern void glClear(unsigned);
extern void glUseProgram(unsigned);
extern void glUniformMatrix4fv(int, int, unsigned char, const float*);
extern void glVertexAttribPointer(unsigned,
                                  int,
                                  unsigned,
                                  unsigned char,
                                  int,
                                  const void*);
extern void glEnableVertexAttribArray(unsigned);
extern void glDrawArrays(unsigned, int, int);
extern void glReadPixels(int, int, int, int, unsigned, unsigned, void*);

enum {
  kEglNone = 0x3038,
  kEglRenderableType = 0x3040,
  kEglSurfaceType = 0x3033,
  kEglRed = 0x3024,
  kEglGreen = 0x3023,
  kEglBlue = 0x3022,
  kEglAlpha = 0x3021,
  kEglWidth = 0x3057,
  kEglHeight = 0x3056,
  kEglClientVersion = 0x3098,
  kGlExternal = 0x8D65,
  kGlNearest = 0x2600,
  kGlMagFilter = 0x2800,
  kGlMinFilter = 0x2801,
  kGlFloat = 0x1406,
  kGlLinkStatus = 0x8B82,
  kGlVertexShader = 0x8B31,
  kGlFragmentShader = 0x8B30,
  kGlColorBuffer = 0x4000,
  kGlStrip = 5,
  kGlRgba = 0x1908,
  kGlUnsignedByte = 0x1401,
};

static unsigned program;
static int a_pos, a_tex, u_m, width, height;

static unsigned shader(JNIEnv* env, unsigned type, jstring source) {
  const char* s = (*env)->GetStringUTFChars(env, source, 0);
  const unsigned sh = glCreateShader(type);
  glShaderSource(sh, 1, &s, 0);
  glCompileShader(sh);
  (*env)->ReleaseStringUTFChars(env, source, s);
  return sh;
}

// A context current on a pbuffer and the program. The external texture's name;
// 0 on a failure.
JNIEXPORT jint JNICALL Java_com_acl_stgl_Main_nSetUp(JNIEnv* env,
                                                     jclass cls,
                                                     jint w,
                                                     jint h,
                                                     jstring vs,
                                                     jstring fs) {
  (void)cls;
  EGLDisplay d = eglGetDisplay(0);
  if (!eglInitialize(d, 0, 0))
    return 0;
  const EGLint attrs[] = {
      kEglRenderableType, 4, kEglRed,         8, kEglGreen, 8, kEglBlue, 8,
      kEglAlpha,          8, kEglSurfaceType, 1, kEglNone};
  EGLConfig config;
  EGLint n = 0;
  if (!eglChooseConfig(d, attrs, &config, 1, &n) || n < 1)
    return 0;
  const EGLint version[] = {kEglClientVersion, 2, kEglNone};
  const EGLint size[] = {kEglWidth, w, kEglHeight, h, kEglNone};
  EGLContext c = eglCreateContext(d, config, 0, version);
  EGLSurface s = eglCreatePbufferSurface(d, config, size);
  if (c == 0 || s == 0 || !eglMakeCurrent(d, s, s, c))
    return 0;
  program = glCreateProgram();
  glAttachShader(program, shader(env, kGlVertexShader, vs));
  glAttachShader(program, shader(env, kGlFragmentShader, fs));
  glLinkProgram(program);
  int linked = 0;
  glGetProgramiv(program, kGlLinkStatus, &linked);
  if (!linked)
    return 0;
  a_pos = glGetAttribLocation(program, "aPos");
  a_tex = glGetAttribLocation(program, "aTex");
  u_m = glGetUniformLocation(program, "uM");
  width = w;
  height = h;
  unsigned tex = 0;
  glGenTextures(1, &tex);
  glBindTexture(kGlExternal, tex);
  glTexParameteri(kGlExternal, kGlMinFilter, kGlNearest);
  glTexParameteri(kGlExternal, kGlMagFilter, kGlNearest);
  return (jint)tex;
}

// Draws the external texture through `m`.
JNIEXPORT void JNICALL Java_com_acl_stgl_Main_nDraw(JNIEnv* env,
                                                    jclass cls,
                                                    jfloatArray m) {
  (void)cls;
  static const float kQuad[] = {-1, -1, 1, -1, -1, 1, 1, 1};
  static const float kUv[] = {0, 0, 1, 0, 0, 1, 1, 1};
  float matrix[16];
  (*env)->GetFloatArrayRegion(env, m, 0, 16, matrix);
  glViewport(0, 0, width, height);
  glClearColor(0, 0, 0, 1);
  glClear(kGlColorBuffer);
  glUseProgram(program);
  glUniformMatrix4fv(u_m, 1, 0, matrix);
  glVertexAttribPointer((unsigned)a_pos, 2, kGlFloat, 0, 0, kQuad);
  glEnableVertexAttribArray((unsigned)a_pos);
  glVertexAttribPointer((unsigned)a_tex, 2, kGlFloat, 0, 0, kUv);
  glEnableVertexAttribArray((unsigned)a_tex);
  glDrawArrays(kGlStrip, 0, 4);
}

// The pixel at (x, y) from the bottom left, as 0xRRGGBB.
JNIEXPORT jint JNICALL Java_com_acl_stgl_Main_nRead(JNIEnv* env,
                                                    jclass cls,
                                                    jint x,
                                                    jint y) {
  (void)env;
  (void)cls;
  unsigned char px[4] = {0};
  glReadPixels(x, y, 1, 1, kGlRgba, kGlUnsignedByte, px);
  return (px[0] << 16) | (px[1] << 8) | px[2];
}

// A renderer's own thread, which Java does not know unless `attach`: it draws
// frames to a surface Java made on a SurfaceTexture.
struct own_thread {
  JavaVM* vm;
  EGLDisplay display;
  EGLContext context;
  EGLSurface surface;
  int attach;
  int failed;  // the step that did, or 0
};

static void* render(void* p) {
  struct own_thread* t = p;
  JNIEnv* env = 0;
  if (t->attach && (*t->vm)->AttachCurrentThread(t->vm, &env, 0) != JNI_OK) {
    t->failed = 1;
    return 0;
  }
  if (!eglMakeCurrent(t->display, t->surface, t->surface, t->context))
    t->failed = eglGetError();
  for (int i = 0; i < 3 && !t->failed; ++i) {
    glClearColor(0, 1, 0, 1);
    glClear(kGlColorBuffer);
    if (!eglSwapBuffers(t->display, t->surface))
      t->failed = 3;
  }
  eglMakeCurrent(t->display, 0, 0, 0);
  // As attached, or not, as it was before the swaps.
  env = 0;
  const int there =
      (*t->vm)->GetEnv(t->vm, (void**)&env, JNI_VERSION_1_6) == JNI_OK;
  if (!t->failed && there != t->attach)
    t->failed = 4;
  if (t->attach)
    (*t->vm)->DetachCurrentThread(t->vm);
  return 0;
}

JNIEXPORT jint JNICALL Java_com_acl_stgl_Main_nOwnThread(JNIEnv* env,
                                                         jclass cls,
                                                         jlong display,
                                                         jlong context,
                                                         jlong surface,
                                                         jboolean attach) {
  (void)cls;
  struct own_thread t = {
      0, (EGLDisplay)display, (EGLContext)context, (EGLSurface)surface, attach,
      0};
  (*env)->GetJavaVM(env, &t.vm);
  pthread_t id;
  if (pthread_create(&id, 0, render, &t) != 0)
    return 5;
  pthread_join(id, 0);
  return t.failed;
}
