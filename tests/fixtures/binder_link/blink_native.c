// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
//
// The native library the server's and the client's APKs each carry
// (run_binder_link_test.py). It says which Main$Code JNI_OnLoad's FindClass
// gave, as the two apps each have a class of that name, and whether FindClass
// finds com.acl.blink.Only, which the server's app alone has, on a thread of
// the library's own. Such a thread has no Java caller, so a4l looks in a class
// loader it keeps (bionic_runtime.cpp, w_FindClass).
#include <jni.h>
#include <pthread.h>

static JavaVM* g_vm;
static jclass g_at_load;

static void* find(void* out) {
  JNIEnv* env;
  if ((*g_vm)->AttachCurrentThread(g_vm, &env, 0) != JNI_OK)
    return 0;
  if ((*env)->FindClass(env, "com/acl/blink/Only"))
    *(jboolean*)out = JNI_TRUE;
  else
    (*env)->ExceptionClear(env);
  (*g_vm)->DetachCurrentThread(g_vm);
  return 0;
}

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void* reserved) {
  (void)reserved;
  JNIEnv* env;
  if ((*vm)->GetEnv(vm, (void**)&env, JNI_VERSION_1_6) != JNI_OK)
    return JNI_ERR;
  jclass c = (*env)->FindClass(env, "com/acl/blink/Main$Code");
  if (!c)
    return JNI_ERR;
  g_vm = vm;
  g_at_load = (*env)->NewGlobalRef(env, c);
  return JNI_VERSION_1_6;
}

JNIEXPORT jclass JNICALL Java_com_acl_blink_Main_00024Code_atLoad(JNIEnv* env,
                                                                  jclass cls) {
  (void)env;
  (void)cls;
  return g_at_load;
}

JNIEXPORT jboolean JNICALL Java_com_acl_blink_Main_00024Code_only(JNIEnv* env,
                                                                  jclass cls) {
  (void)env;
  (void)cls;
  jboolean found = JNI_FALSE;
  pthread_t t;
  if (pthread_create(&t, 0, find, &found) == 0)
    pthread_join(t, 0);
  return found;
}
