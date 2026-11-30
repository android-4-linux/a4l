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
