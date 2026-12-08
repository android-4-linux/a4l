// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; the public JNI and dlfcn ABIs. No
// GPL-3.0 sources.
//
// The loader half of tests/fixtures/engine_loader: it links no GL. openEngine
// opens libengine.so with dlopen, as Unity's libmain.so opens libunity.so;
// start hands the view's window to the engine.
#include <android/log.h>
#include <dlfcn.h>
#include <jni.h>

typedef struct ANativeWindow ANativeWindow;
extern ANativeWindow* ANativeWindow_fromSurface(JNIEnv*, jobject);

static int (*g_engine_start)(ANativeWindow*, int, int);

JNIEXPORT jboolean JNICALL
Java_com_acl_engineloader_Main_openEngine(JNIEnv* env, jclass cls) {
  (void)env;
  (void)cls;
  void* h = dlopen("libengine.so", RTLD_NOW);
  if (h == NULL) {
    __android_log_print(ANDROID_LOG_INFO, "acl", "ENGINE: dlopen: %s",
                        dlerror());
    return JNI_FALSE;
  }
  g_engine_start = (int (*)(ANativeWindow*, int, int))dlsym(h, "engine_start");
  return g_engine_start != NULL ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_com_acl_engineloader_Main_start(JNIEnv* env,
                                                                jclass cls,
                                                                jobject surface,
                                                                jint width,
                                                                jint height) {
  (void)cls;
  if (g_engine_start == NULL)
    return JNI_FALSE;
  ANativeWindow* w = ANativeWindow_fromSurface(env, surface);
  return w != NULL && g_engine_start(w, width, height) ? JNI_TRUE : JNI_FALSE;
}
