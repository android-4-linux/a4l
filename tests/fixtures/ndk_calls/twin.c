// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
//
// A library of a second package's. The app has a class of the same name as the
// one it looks for as it is loaded.
#include <jni.h>

static jclass twin;

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void* reserved) {
  (void)reserved;
  JNIEnv* env = NULL;
  if ((*vm)->GetEnv(vm, (void**)&env, JNI_VERSION_1_6) != JNI_OK)
    return JNI_ERR;
  jclass c = (*env)->FindClass(env, "com/acl/ndkcalls/Twin");
  if (c == NULL)
    return JNI_ERR;
  twin = (*env)->NewGlobalRef(env, c);
  return JNI_VERSION_1_6;
}

JNIEXPORT jclass JNICALL Java_com_acl_ndkcalls_Twin_found(JNIEnv* env,
                                                          jclass cls) {
  (void)cls;
  return (*env)->NewLocalRef(env, twin);
}
