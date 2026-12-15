// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; the JNI Invocation API. No GPL-3.0 sources.
#pragma once

#include <jni.h>

namespace acl::svc {

// The calling thread's JNIEnv, for a host service's own thread (a D-Bus event
// loop, a poll loop) that reports to Java. A thread the VM does not know is
// attached as a daemon, and detached when it ends: ART ends the process when a
// thread exits attached, and such a thread does end, as GeoClue's does when the
// app stops listening for locations. Null where there is no VM or it refuses.
inline JNIEnv* thread_env(JavaVM* vm) {
  if (vm == nullptr)
    return nullptr;
  JNIEnv* env = nullptr;
  if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK)
    return env;
  struct AtExit {
    JavaVM* vm = nullptr;
    ~AtExit() {
      if (vm != nullptr)
        vm->DetachCurrentThread();
    }
  };
  static thread_local AtExit at_exit;
  if (vm->AttachCurrentThreadAsDaemon(reinterpret_cast<void**>(&env),
                                      nullptr) != JNI_OK)
    return nullptr;
  at_exit.vm = vm;
  return env;
}

}  // namespace acl::svc
