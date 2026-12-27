// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; the native methods as AOSP's
// frameworks/base/media/java/android/media/audiofx/{AudioEffect,Visualizer}.java
// declare them (Apache-2.0). No GPL-3.0 sources.
#include "runtime/audio_effect_jni.h"

#include <string>

#include "log/log.h"

namespace acl::runtime {
namespace {

constexpr const char* kTag = "acl.audio.effect";
constexpr const char* kEffect = "android/media/audiofx/AudioEffect";
constexpr const char* kVisualizer = "android/media/audiofx/Visualizer";

// AudioEffect.ERROR_INVALID_OPERATION and Visualizer's: the constructor throws
// UnsupportedOperationException for it.
constexpr jint kNoEffects = -5;

void JNICALL nop_static(JNIEnv* /*env*/, jclass /*cls*/) {}
void JNICALL nop(JNIEnv* /*env*/, jobject /*thiz*/) {}

jobjectArray JNICALL no_descriptors(JNIEnv* env, jclass /*cls*/) {
  jclass d = env->FindClass("android/media/audiofx/AudioEffect$Descriptor");
  return d != nullptr ? env->NewObjectArray(0, d, nullptr) : nullptr;
}

jobjectArray JNICALL no_descriptors_for(JNIEnv* env, jclass cls, jint) {
  return no_descriptors(env, cls);
}

jint JNICALL effect_setup(JNIEnv*,
                          jobject,
                          jobject,
                          jstring,
                          jstring,
                          jint,
                          jint,
                          jint,
                          jstring,
                          jintArray,
                          jobjectArray,
                          jobject,
                          jboolean) {
  return kNoEffects;
}

jint JNICALL
visualizer_setup(JNIEnv*, jobject, jobject, jint, jintArray, jobject) {
  return kNoEffects;
}

// The sizes and rate Android documents, for an app that asks before it makes
// one.
jintArray JNICALL capture_sizes(JNIEnv* env, jclass /*cls*/) {
  const jint range[] = {128, 1024};
  jintArray out = env->NewIntArray(2);
  if (out != nullptr)
    env->SetIntArrayRegion(out, 0, 2, range);
  return out;
}

jint JNICALL capture_rate(JNIEnv* /*env*/, jclass /*cls*/) {
  return 20000;  // millihertz
}

struct Method {
  const char* name;
  const char* sig;
  void* fn;
};

template <std::size_t N>
void bind(JNIEnv* env, jclass cls, const Method (&methods)[N]) {
  std::size_t bound = 0;
  for (const Method& m : methods) {
    const JNINativeMethod nm{const_cast<char*>(m.name),
                             const_cast<char*>(m.sig), m.fn};
    if (env->RegisterNatives(cls, &nm, 1) == JNI_OK) {
      ++bound;
    } else {
      env->ExceptionClear();
      log::w(kTag, "{} {} is not declared here", m.name, m.sig);
    }
  }
  log::i(kTag, "no audio effects on this host ({} of {} natives)", bound, N);
}

// The other natives of both classes are called on a made object only, and none
// is made.
// NOLINTBEGIN(bugprone-casting-through-void)
void bind_effect(JNIEnv* env, jclass cls) {
  const Method methods[] = {
      {"native_init", "()V", reinterpret_cast<void*>(nop_static)},
      {"native_setup",
       "(Ljava/lang/Object;Ljava/lang/String;Ljava/lang/String;III"
       "Ljava/lang/String;[I[Ljava/lang/Object;Landroid/os/Parcel;Z)I",
       reinterpret_cast<void*>(effect_setup)},
      {"native_finalize", "()V", reinterpret_cast<void*>(nop)},
      {"native_release", "()V", reinterpret_cast<void*>(nop)},
      {"native_query_effects", "()[Ljava/lang/Object;",
       reinterpret_cast<void*>(no_descriptors)},
      {"native_query_pre_processing", "(I)[Ljava/lang/Object;",
       reinterpret_cast<void*>(no_descriptors_for)},
  };
  bind(env, cls, methods);
}

void bind_visualizer(JNIEnv* env, jclass cls) {
  const Method methods[] = {
      {"native_init", "()V", reinterpret_cast<void*>(nop_static)},
      {"native_setup", "(Ljava/lang/Object;I[ILandroid/os/Parcel;)I",
       reinterpret_cast<void*>(visualizer_setup)},
      {"native_finalize", "()V", reinterpret_cast<void*>(nop)},
      {"native_release", "()V", reinterpret_cast<void*>(nop)},
      {"getCaptureSizeRange", "()[I", reinterpret_cast<void*>(capture_sizes)},
      {"getMaxCaptureRate", "()I", reinterpret_cast<void*>(capture_rate)},
  };
  bind(env, cls, methods);
}
// NOLINTEND(bugprone-casting-through-void)

}  // namespace

void register_audio_effect_natives(JNIEnv* env, jclass caller) {
  struct Class {
    const char* name;
    void (*bind)(JNIEnv*, jclass);
  };
  for (const Class& c :
       {Class{kEffect, bind_effect}, Class{kVisualizer, bind_visualizer}}) {
    jclass cls = env->FindClass(c.name);
    if (cls == nullptr) {
      env->ExceptionClear();
      continue;
    }
    if (caller == nullptr || env->IsSameObject(cls, caller) == JNI_TRUE)
      c.bind(env, cls);
    env->DeleteLocalRef(cls);
  }
}

}  // namespace acl::runtime
