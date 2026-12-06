// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l. No GPL-3.0 sources.
#ifndef ACL_RUNTIME_NATIVE_ACTIVITY_JNI_H
#define ACL_RUNTIME_NATIVE_ACTIVITY_JNI_H

#include <jni.h>

namespace acl::runtime {

// Binds android.app.NativeActivity's natives (the app's ANativeActivity: its
// library, its callbacks, its window and input queue) and android.view.
// InputQueue's (a queue in a4l's libandroid.so). Needs the bionic loader: the
// app's library is bionic code.
void register_native_activity_natives(JNIEnv* env);

}  // namespace acl::runtime

#endif  // ACL_RUNTIME_NATIVE_ACTIVITY_JNI_H
