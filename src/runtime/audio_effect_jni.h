// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; the native methods as AOSP's
// frameworks/base/media/java/android/media/audiofx/{AudioEffect,Visualizer}.java
// declare them (Apache-2.0). No GPL-3.0 sources.
#ifndef ACL_RUNTIME_AUDIO_EFFECT_JNI_H_
#define ACL_RUNTIME_AUDIO_EFFECT_JNI_H_

#include <jni.h>

namespace acl::runtime {

// The natives of android.media.audiofx's AudioEffect and Visualizer, on a host
// with no effects: the list of them is empty, so AcousticEchoCanceler and
// NoiseSuppressor say they are not available, and making one fails as the class
// documents for a device without it (UnsupportedOperationException).
//
// `caller` is the class whose initializer loads the library,
// libaudioeffect_jni, which a4l does not have; that load is taken as done
// (jvm_vm.cpp). Only that class's natives are registered, since registering the
// other's would wait for its initializer, which may be waiting for this one's.
// Null for both.
void register_audio_effect_natives(JNIEnv* env, jclass caller);

}  // namespace acl::runtime

#endif  // ACL_RUNTIME_AUDIO_EFFECT_JNI_H_
