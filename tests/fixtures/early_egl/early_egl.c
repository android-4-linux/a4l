// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; the public EGL 1.4 and JNI ABIs. No
// GPL-3.0 sources.
//
// The native half of tests/fixtures/early_egl/Main.java: get and initialize the
// default EGL display, from onCreate, on the app's main thread.
#include <jni.h>

typedef void* EGLDisplay;
typedef unsigned int EGLBoolean;
typedef int EGLint;
extern EGLDisplay eglGetDisplay(void*);
extern EGLBoolean eglInitialize(EGLDisplay, EGLint*, EGLint*);

JNIEXPORT jboolean JNICALL Java_com_acl_earlyegl_Main_initDisplay(JNIEnv* env,
                                                                  jclass cls) {
  (void)env;
  (void)cls;
  EGLDisplay d = eglGetDisplay(0);
  if (d == 0)
    return JNI_FALSE;
  EGLint major = 0, minor = 0;
  return eglInitialize(d, &major, &minor) ? JNI_TRUE : JNI_FALSE;
}
