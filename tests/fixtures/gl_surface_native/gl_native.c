// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
//
// The native half of gl_surface_native/Main.java: GL calls through a4l's bionic
// libGLESv2.so on the GLSurfaceView's GL thread, with the context Java's EGL
// made current. No context where native GL looks gives a null version and no
// green.
#include <jni.h>
#include <stddef.h>

typedef unsigned int GLenum;
typedef unsigned int GLbitfield;
typedef float GLfloat;
typedef unsigned char GLubyte;

#define GL_VERSION 0x1F02
#define GL_COLOR_BUFFER_BIT 0x00004000

extern const GLubyte* glGetString(GLenum name);
extern void glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
extern void glClear(GLbitfield mask);

JNIEXPORT jstring JNICALL Java_com_acl_glnative_Main_nativeVersion(JNIEnv* env,
                                                                   jclass c) {
  (void)c;
  const GLubyte* v = glGetString(GL_VERSION);
  return v != NULL ? (*env)->NewStringUTF(env, (const char*)v) : NULL;
}

// 0x20, 0xC0, 0x20: the green the shared screenshot check knows.
JNIEXPORT void JNICALL Java_com_acl_glnative_Main_nativeDraw(JNIEnv* env,
                                                             jclass c) {
  (void)env;
  (void)c;
  glClearColor(0x20 / 255.0f, 0xC0 / 255.0f, 0x20 / 255.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
}

// ANativeWindow_* from libnativewindow.so and ASurfaceTexture_* from
// libandroid.so, as <android/native_window.h> and <android/surface_texture.h>
// declare them.
typedef struct ANativeWindow ANativeWindow;
typedef struct ASurfaceTexture ASurfaceTexture;
int32_t ANativeWindow_getBuffersDataSpace(ANativeWindow*);
ASurfaceTexture* ASurfaceTexture_fromSurfaceTexture(JNIEnv*, jobject);
void ASurfaceTexture_release(ASurfaceTexture*);
ANativeWindow* ASurfaceTexture_acquireANativeWindow(ASurfaceTexture*);
int ASurfaceTexture_attachToGLContext(ASurfaceTexture*, uint32_t);
int ASurfaceTexture_detachFromGLContext(ASurfaceTexture*);
int ASurfaceTexture_updateTexImage(ASurfaceTexture*);
void ASurfaceTexture_getTransformMatrix(ASurfaceTexture*, float[16]);
int64_t ASurfaceTexture_getTimestamp(ASurfaceTexture*);
void glGenTextures(int, unsigned*);
void glDeleteTextures(int, const unsigned*);

// On the GL thread, with a SurfaceTexture that is on no context: its matrix and
// timestamp are the Java object's, it goes onto this thread's context and comes
// off it, a window is made on it, and a call that fails is an error and not an
// exception. 0, or the step that failed.
JNIEXPORT jint JNICALL
Java_com_acl_glnative_Main_nativeSurfaceTexture(JNIEnv* env,
                                                jclass c,
                                                jobject obj,
                                                jfloatArray matrix) {
  (void)c;
  if (ASurfaceTexture_fromSurfaceTexture(env, 0) != 0)
    return 1;
  ASurfaceTexture* st = ASurfaceTexture_fromSurfaceTexture(env, obj);
  if (st == 0)
    return 2;
  float got[16], want[16];
  for (int i = 0; i < 16; i++)
    got[i] = -7.0f;
  ASurfaceTexture_getTransformMatrix(st, got);
  (*env)->GetFloatArrayRegion(env, matrix, 0, 16, want);
  int rc = 0;
  for (int i = 0; i < 16; i++) {
    if (got[i] != want[i])
      rc = 3;
  }
  unsigned tex = 0;
  glGenTextures(1, &tex);
  ANativeWindow* window = ASurfaceTexture_acquireANativeWindow(st);
  if (rc == 0 && ASurfaceTexture_getTimestamp(st) != 0)
    rc = 4;
  if (rc == 0 && ASurfaceTexture_attachToGLContext(st, tex) != 0)
    rc = 6;
  if (rc == 0 && ASurfaceTexture_updateTexImage(st) != 0)
    rc = 7;
  if (rc == 0 && ASurfaceTexture_detachFromGLContext(st) != 0)
    rc = 9;
  if (rc == 0 &&
      (window == 0 || ANativeWindow_getBuffersDataSpace(window) != 0 ||
       ANativeWindow_getBuffersDataSpace(0) >= 0))
    rc = 10;
  // An object with no such methods: an error, and no exception left behind.
  ASurfaceTexture* other = ASurfaceTexture_fromSurfaceTexture(env, matrix);
  if (rc == 0 && (other == 0 || ASurfaceTexture_updateTexImage(other) >= 0 ||
                  ASurfaceTexture_getTimestamp(other) >= 0))
    rc = 5;
  if (rc == 0 && (*env)->ExceptionCheck(env))
    rc = 8;
  ASurfaceTexture_release(other);
  glDeleteTextures(1, &tex);
  ASurfaceTexture_release(st);
  ASurfaceTexture_release(0);
  return rc;
}

// The NDK's system fonts and Vulkan, as Google Maps' libelements.so links them.
// 0, or the number of the check that failed.
typedef struct AFont AFont;
typedef struct AFontMatcher AFontMatcher;
typedef struct ASystemFontIterator ASystemFontIterator;
ASystemFontIterator* ASystemFontIterator_open(void);
AFont* ASystemFontIterator_next(ASystemFontIterator*);
void ASystemFontIterator_close(ASystemFontIterator*);
void AFont_close(AFont*);
const char* AFont_getFontFilePath(const AFont*);
uint16_t AFont_getWeight(const AFont*);
_Bool AFont_isItalic(const AFont*);
AFontMatcher* AFontMatcher_create(void);
void AFontMatcher_destroy(AFontMatcher*);
void AFontMatcher_setStyle(AFontMatcher*, uint16_t, _Bool);
AFont* AFontMatcher_match(const AFontMatcher*,
                          const char*,
                          const uint16_t*,
                          uint32_t,
                          uint32_t*);
int access(const char*, int);
int32_t vkCreateInstance(const void*, const void*, void**);
int32_t vkEnumerateInstanceExtensionProperties(const char*, uint32_t*, void*);
void* vkGetInstanceProcAddr(void*, const char*);
void vkCmdDraw(void*, uint32_t, uint32_t, uint32_t, uint32_t);

static int same(const char* a, const char* b) {
  while (*a != 0 && *a == *b)
    a++, b++;
  return *a == *b;
}

JNIEXPORT jint JNICALL Java_com_acl_glnative_Main_nativeLinked(JNIEnv* env,
                                                               jclass cls) {
  (void)env;
  (void)cls;
  int fonts = 0;
  ASystemFontIterator* it = ASystemFontIterator_open();
  for (AFont* f; (f = ASystemFontIterator_next(it)) != 0; fonts++) {
    const int there = access(AFont_getFontFilePath(f), 4) == 0;
    AFont_close(f);
    if (!there)
      return 1;
  }
  ASystemFontIterator_close(it);
  if (fonts < 2)
    return 2;
  static const uint16_t text[] = {'a', '4', 'l'};
  AFontMatcher* m = AFontMatcher_create();
  AFontMatcher_setStyle(m, 700, 1);
  uint32_t run = 0;
  AFont* bold = AFontMatcher_match(m, "sans-serif", text, 3, &run);
  if (bold == 0 || run != 3 || AFont_getWeight(bold) != 700 ||
      !AFont_isItalic(bold))
    return 3;
  AFont* mono = AFontMatcher_match(m, "serif-monospace", text, 3, &run);
  AFont* unknown = AFontMatcher_match(m, "no-such-family", text, 3, &run);
  if (mono == 0 || unknown == 0 ||
      same(AFont_getFontFilePath(mono), AFont_getFontFilePath(bold)) ||
      !same(AFont_getFontFilePath(unknown), AFont_getFontFilePath(bold)))
    return 4;
  AFont_close(bold);
  AFont_close(mono);
  AFont_close(unknown);
  AFontMatcher_destroy(m);
  // No driver: no extensions, no instance.
  uint32_t count = 1;
  void* instance = &count;
  if (vkEnumerateInstanceExtensionProperties(0, &count, 0) != 0 || count != 0)
    return 5;
  if (vkCreateInstance(0, 0, &instance) != -9 || instance != 0)
    return 6;
  if (vkGetInstanceProcAddr(0, "vkCreateInstance") != (void*)vkCreateInstance ||
      vkGetInstanceProcAddr(0, "vkCmdDraw") != 0 || (void*)vkCmdDraw == 0)
    return 7;
  return 0;
}
