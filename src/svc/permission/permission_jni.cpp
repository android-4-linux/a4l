// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l native seam binding org.acl.internal.HostPermissions to
// svc/permission (the XDG permission store). No GPL-3.0 sources.
#include "svc/permission/permission_jni.h"

#include <string>
#include <string_view>

#include "log/log.h"
#include "svc/jni_thread.h"
#include "svc/permission/access_dialog.h"
#include "svc/permission/permission_store.h"

namespace acl::permission {
namespace {

constexpr std::string_view kTag = "svc.permission";

std::string utf(JNIEnv* env, jstring j) {
  if (j == nullptr)
    return {};
  const char* c = env->GetStringUTFChars(j, nullptr);
  std::string s(c != nullptr ? c : "");
  if (c != nullptr)
    env->ReleaseStringUTFChars(j, c);
  return s;
}

jboolean JNICALL n_device_allowed(JNIEnv* env,
                                  jclass,
                                  jstring jdevice,
                                  jstring japp) {
  try {
    return device_allowed(utf(env, jdevice), utf(env, japp)) ? JNI_TRUE
                                                             : JNI_FALSE;
  } catch (...) {
    return JNI_FALSE;
  }
}

jboolean JNICALL n_device_refused_once(JNIEnv* env,
                                       jclass,
                                       jstring jdevice,
                                       jstring japp) {
  try {
    return device_refused_once(utf(env, jdevice), utf(env, japp)) ? JNI_TRUE
                                                                  : JNI_FALSE;
  } catch (...) {
    return JNI_FALSE;
  }
}

jboolean JNICALL n_device_request(JNIEnv* env,
                                  jclass,
                                  jstring jdevice,
                                  jstring japp,
                                  jstring jlabel,
                                  jboolean refused_only) {
  try {
    return device_request(utf(env, jdevice), utf(env, japp), utf(env, jlabel),
                          refused_only == JNI_TRUE)
               ? JNI_TRUE
               : JNI_FALSE;
  } catch (...) {
    return JNI_FALSE;
  }
}

// One question whose answer is for this time only: nothing is stored.
jboolean JNICALL n_ask_once(JNIEnv* env,
                            jclass,
                            jstring jquestion,
                            jstring japp,
                            jstring jlabel) {
  try {
    return show_dialog(utf(env, jquestion), utf(env, japp), utf(env, jlabel)) ==
                   Answer::kGranted
               ? JNI_TRUE
               : JNI_FALSE;
  } catch (...) {
    return JNI_FALSE;
  }
}

void JNICALL n_forget_answers(JNIEnv* env, jclass, jstring japp) {
  try {
    forget_answers(utf(env, japp));
  } catch (...) {
  }
}

// HostPermissions.storeChanged(String), called on the store watcher's thread.
// Its connection is the watcher's alone, and the Java side only posts to the
// main thread, so nothing waits on that thread.
JavaVM* g_vm = nullptr;
jclass g_cls = nullptr;  // global ref
jmethodID g_store_changed = nullptr;

void store_changed(const std::string& app) {
  JNIEnv* env = svc::thread_env(g_vm);
  if (env == nullptr)
    return;
  jstring japp = env->NewStringUTF(app.c_str());
  if (japp != nullptr) {
    env->CallStaticVoidMethod(g_cls, g_store_changed, japp);
    env->DeleteLocalRef(japp);
  }
  if (env->ExceptionCheck() == JNI_TRUE)
    env->ExceptionClear();
}

jboolean JNICALL n_watch_store(JNIEnv*, jclass) {
  try {
    if (g_vm == nullptr || g_cls == nullptr || g_store_changed == nullptr)
      return JNI_FALSE;
    return watch_store(&store_changed) ? JNI_TRUE : JNI_FALSE;
  } catch (...) {
    return JNI_FALSE;
  }
}

}  // namespace

void register_permission_natives(JNIEnv* env) {
  jclass cls = env->FindClass("org/acl/internal/HostPermissions");
  if (cls == nullptr) {
    env->ExceptionClear();
    log::w(kTag, "org.acl.internal.HostPermissions not on the classpath");
    return;
  }
  const JNINativeMethod m[] = {
      {const_cast<char*>("nDeviceAllowed"),
       const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)Z"),
       reinterpret_cast<void*>(&n_device_allowed)},
      {const_cast<char*>("nDeviceRequest"),
       const_cast<char*>(
           "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Z)Z"),
       reinterpret_cast<void*>(&n_device_request)},
      {const_cast<char*>("nAskOnce"),
       const_cast<char*>(
           "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)Z"),
       reinterpret_cast<void*>(&n_ask_once)},
      {const_cast<char*>("nDeviceRefusedOnce"),
       const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)Z"),
       reinterpret_cast<void*>(&n_device_refused_once)},
      {const_cast<char*>("nForgetAnswers"),
       const_cast<char*>("(Ljava/lang/String;)V"),
       reinterpret_cast<void*>(&n_forget_answers)},
      {const_cast<char*>("nWatchStore"), const_cast<char*>("()Z"),
       reinterpret_cast<void*>(&n_watch_store)},
  };
  if (env->RegisterNatives(cls, m, sizeof(m) / sizeof(m[0])) != JNI_OK) {
    env->ExceptionClear();
    log::w(kTag, "RegisterNatives(HostPermissions) failed");
    env->DeleteLocalRef(cls);
    return;
  }
  g_store_changed =
      env->GetStaticMethodID(cls, "storeChanged", "(Ljava/lang/String;)V");
  if (g_store_changed == nullptr) {
    env->ExceptionClear();
  } else {
    env->GetJavaVM(&g_vm);
    g_cls = static_cast<jclass>(env->NewGlobalRef(cls));
  }
  env->DeleteLocalRef(cls);
}

}  // namespace acl::permission
