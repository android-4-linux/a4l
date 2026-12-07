// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l native seam binding org.acl.internal.PowerBridge (clean-room)
// to the svc/power host backend (systemd-logind session state + inhibitor wake
// locks, power-profiles battery-saver, kernel thermal zones →
// android.os.PowerManager / IThermalService). No GPL-3.0 sources.
#include "svc/power/power_jni.h"

#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include "log/log.h"
#include "svc/power/backlight.h"
#include "svc/power/power_backend.h"

namespace acl::power {
namespace {

constexpr std::string_view kTag = "svc.power";

// The process-wide power backend, created on first native registration and kept
// alive for the VM lifetime (owns the D-Bus connection + async event loop, and
// the inhibitor fds held for live wake locks).
std::unique_ptr<IPowerBackend>& backend() {
  static std::unique_ptr<IPowerBackend> b;
  return b;
}

// PowerBridge.nSnapshot(): the power state as one int[], in the order the Java
// bridge unpacks: [interactive(0/1), powerSave(0/1), deviceIdle(0/1),
// thermalStatus].
jintArray JNICALL n_snapshot(JNIEnv* env, jclass) {
  AndroidPowerState s;
  if (const IPowerBackend* b = backend().get())
    s = b->snapshot();
  jint vals[4] = {s.interactive ? 1 : 0, s.power_save ? 1 : 0,
                  s.device_idle ? 1 : 0, s.thermal_status};
  jintArray arr = env->NewIntArray(4);
  if (arr != nullptr)
    env->SetIntArrayRegion(arr, 0, 4, vals);
  return arr;
}

// PowerBridge.nAcquireWakeLock(flags, tag): take a host inhibitor; returns the
// cookie to release with (0 when unbacked — the Java side still treats the lock
// as held).
jlong JNICALL n_acquire_wake_lock(JNIEnv* env,
                                  jclass,
                                  jint flags,
                                  jstring tag) {
  std::string t;
  if (tag != nullptr) {
    if (const char* c = env->GetStringUTFChars(tag, nullptr)) {
      t.assign(c);
      env->ReleaseStringUTFChars(tag, c);
    }
  }
  IPowerBackend* b = backend().get();
  return b != nullptr ? static_cast<jlong>(b->acquire_wake_lock(flags, t)) : 0;
}

// PowerBridge.nReleaseWakeLock(cookie): drop the inhibitor taken for that
// cookie.
void JNICALL n_release_wake_lock(JNIEnv*, jclass, jlong cookie) {
  if (IPowerBackend* b = backend().get())
    b->release_wake_lock(static_cast<long>(cookie));
}

// For the backlight watch thread: the VM, and PowerBridge (on the app's class
// path, which FindClass on a thread of ours would not search) with its
// onScreenBrightnessChanged.
JavaVM* g_vm = nullptr;
jclass g_bridge = nullptr;
jmethodID g_on_brightness = nullptr;

// PowerBridge.nWatchScreenBrightness(): watch the backlight on a thread of its
// own and tell PowerBridge of each change. False where there is no backlight to
// watch; true once one is watched (a second call watches nothing more).
jboolean JNICALL n_watch_screen_brightness(JNIEnv*, jclass) {
  static std::once_flag started;
  static bool watching = false;
  std::call_once(started, [] {
    const std::optional<Backlight> b = find_backlight();
    if (!b || g_vm == nullptr || g_bridge == nullptr ||
        g_on_brightness == nullptr)
      return;
    watching = true;
    std::thread([b = *b] {
      JNIEnv* env = nullptr;
      JavaVMAttachArgs args{JNI_VERSION_1_6, const_cast<char*>("a4l-backlight"),
                            nullptr};
      if (g_vm->AttachCurrentThreadAsDaemon(reinterpret_cast<void**>(&env),
                                            &args) != JNI_OK)
        return;
      log::i(kTag, "watching backlight {} for brightness changes", b.name);
      watch_backlight(b, [env](int value) {
        env->CallStaticVoidMethod(g_bridge, g_on_brightness,
                                  static_cast<jint>(value));
        if (env->ExceptionCheck())
          env->ExceptionClear();
      });
      g_vm->DetachCurrentThread();
    }).detach();
  });
  return watching ? JNI_TRUE : JNI_FALSE;
}

// PowerBridge.nScreenBrightness(): 0-255, or -1 with no backlight.
jint JNICALL n_screen_brightness(JNIEnv*, jclass) {
  const IPowerBackend* b = backend().get();
  return b != nullptr ? b->screen_brightness() : -1;
}

// PowerBridge.nSetScreenBrightness(value): whether the backlight was set.
jboolean JNICALL n_set_screen_brightness(JNIEnv*, jclass, jint value) {
  IPowerBackend* b = backend().get();
  return b != nullptr && b->set_screen_brightness(static_cast<int>(value))
             ? JNI_TRUE
             : JNI_FALSE;
}

}  // namespace

void register_power_natives(JNIEnv* env) {
  if (!backend())
    backend() = make_power_backend();

  jclass cls = env->FindClass("org/acl/internal/PowerBridge");
  if (cls == nullptr) {
    env->ExceptionClear();
    log::w(kTag,
           "org.acl.internal.PowerBridge not on the boot classpath; "
           "power natives not registered");
    return;
  }
  const JNINativeMethod m[] = {
      {const_cast<char*>("nSnapshot"), const_cast<char*>("()[I"),
       reinterpret_cast<void*>(&n_snapshot)},
      {const_cast<char*>("nAcquireWakeLock"),
       const_cast<char*>("(ILjava/lang/String;)J"),
       reinterpret_cast<void*>(&n_acquire_wake_lock)},
      {const_cast<char*>("nReleaseWakeLock"), const_cast<char*>("(J)V"),
       reinterpret_cast<void*>(&n_release_wake_lock)},
      {const_cast<char*>("nScreenBrightness"), const_cast<char*>("()I"),
       reinterpret_cast<void*>(&n_screen_brightness)},
      {const_cast<char*>("nSetScreenBrightness"), const_cast<char*>("(I)Z"),
       reinterpret_cast<void*>(&n_set_screen_brightness)},
      {const_cast<char*>("nWatchScreenBrightness"), const_cast<char*>("()Z"),
       reinterpret_cast<void*>(&n_watch_screen_brightness)},
  };
  env->GetJavaVM(&g_vm);
  g_bridge = static_cast<jclass>(env->NewGlobalRef(cls));
  g_on_brightness =
      env->GetStaticMethodID(cls, "onScreenBrightnessChanged", "(I)V");
  if (g_on_brightness == nullptr)
    env->ExceptionClear();
  if (env->RegisterNatives(cls, m, static_cast<jint>(std::size(m))) != JNI_OK) {
    env->ExceptionClear();
    log::w(kTag, "RegisterNatives(PowerBridge) failed");
  } else {
    const AndroidPowerState s = backend()->snapshot();
    log::i(kTag,
           "power natives registered (backend: {}; interactive={} "
           "power-save={} idle={} thermal={})",
           backend()->name(), s.interactive, s.power_save, s.device_idle,
           s.thermal_status);
  }
  env->DeleteLocalRef(cls);
}

}  // namespace acl::power
