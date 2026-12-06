// SPDX-License-Identifier: Apache-2.0
// Provenance: android.app.NativeActivity and android.view.InputQueue native
// contracts (AOSP frameworks/base/core/java/android/app/NativeActivity.java
// and android/view/InputQueue.java — method names and descriptors) and the
// NDK's ANativeActivity (android/native_activity.h, Apache-2.0). The
// implementation is a4l's own. No GPL-3.0 sources.
//
// NativeActivity hands its lifecycle to native code: it loads the app's
// library, calls its ANativeActivity_onCreate with an ANativeActivity, and
// from then on calls the callbacks that function set for every lifecycle
// step, for the window (ANativeWindow) and for the input queue (AInputQueue).
// The library is bionic code, so each call is made under this thread's bionic
// thread pointer (RunScope), with the JNIEnv and JavaVM the bionic runtime
// wraps for it. The window is a4l's GL session window, which
// ANativeWindow_fromSurface answers for any Surface that is not an image
// reader's; the input queue is a ring in a4l's libandroid.so.

#include "runtime/native_activity_jni.h"

#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "log/log.h"
#include "ndk/bionic/acl_input_queue.h"
#include "ndk/bionic_runtime.h"

namespace acl::runtime {
namespace {

constexpr const char* kTag = "acl.native-activity";

// The NDK's structs, as android/native_activity.h lays them out. Pointer
// members a4l does not look into are void*.
struct ARect {
  std::int32_t left, top, right, bottom;
};
struct ANativeActivity;
struct ANativeActivityCallbacks {
  void (*onStart)(ANativeActivity*);
  void (*onResume)(ANativeActivity*);
  void* (*onSaveInstanceState)(ANativeActivity*, std::size_t*);
  void (*onPause)(ANativeActivity*);
  void (*onStop)(ANativeActivity*);
  void (*onDestroy)(ANativeActivity*);
  void (*onWindowFocusChanged)(ANativeActivity*, int);
  void (*onNativeWindowCreated)(ANativeActivity*, void*);
  void (*onNativeWindowResized)(ANativeActivity*, void*);
  void (*onNativeWindowRedrawNeeded)(ANativeActivity*, void*);
  void (*onNativeWindowDestroyed)(ANativeActivity*, void*);
  void (*onInputQueueCreated)(ANativeActivity*, void*);
  void (*onInputQueueDestroyed)(ANativeActivity*, void*);
  void (*onContentRectChanged)(ANativeActivity*, const ARect*);
  void (*onConfigurationChanged)(ANativeActivity*);
  void (*onLowMemory)(ANativeActivity*);
};
struct ANativeActivity {
  ANativeActivityCallbacks* callbacks;
  JavaVM* vm;
  JNIEnv* env;
  jobject clazz;
  const char* internalDataPath;
  const char* externalDataPath;
  std::int32_t sdkVersion;
  void* instance;
  void* assetManager;
  const char* obbPath;
};

// What a4l's libandroid.so gives these natives, found through the app's
// library (which links libandroid.so: every NativeActivity library does).
struct Bionic {
  void* (*window_from_surface)(JNIEnv*, jobject) = nullptr;
  void (*window_release)(void*) = nullptr;
  void* (*asset_manager_from_java)(JNIEnv*, jobject) = nullptr;
  void* (*queue_create)() = nullptr;
  int (*queue_push)(void*, const acl_input_event*) = nullptr;
  void (*queue_destroy)(void*) = nullptr;
  void (*free)(void*) = nullptr;
};
Bionic g_bionic;
std::mutex g_bionic_mu;
std::string g_dl_error;  // NativeActivity.getDlError; main thread only

struct NativeCode {
  ANativeActivity activity{};
  ANativeActivityCallbacks callbacks{};
  std::string internal_path, external_path, obb_path;
  void* window = nullptr;
  int window_w = -1, window_h = -1;
};

// Run `f` under this thread's bionic thread pointer, with `activity->env` this
// thread's wrapped env over `env`. Nothing in `f` may use the host's TLS: no
// logging.
template <typename F>
void in_bionic(JNIEnv* env, NativeCode* code, F&& f) {
  ndk::BionicRuntime* rt = ndk::BionicRuntime::get();
  if (rt == nullptr || code == nullptr)
    return;
  if (JNIEnv* w = rt->wrap_env_for_this_thread(env))
    code->activity.env = w;
  {
    ndk::BionicRuntime::RunScope scope(*rt);
    f();
  }
  if (env->ExceptionCheck())
    env->ExceptionClear();
}

NativeCode* code_of(jlong handle) {
  return reinterpret_cast<NativeCode*>(static_cast<std::intptr_t>(handle));
}

std::string utf(JNIEnv* env, jstring s) {
  if (s == nullptr)
    return {};
  const char* c = env->GetStringUTFChars(s, nullptr);
  std::string r = c != nullptr ? c : "";
  if (c != nullptr)
    env->ReleaseStringUTFChars(s, c);
  return r;
}

template <typename T>
void resolve(ndk::BionicRuntime& rt, void* lib, const char* name, T& out) {
  if (out == nullptr)
    out = reinterpret_cast<T>(rt.symbol(lib, name));
}

// Load `path` the way System.loadLibrary would, so a4l's Runtime.nativeLoad
// runs its JNI_OnLoad and binds its natives with the app's class loader.
// Empty on success, else why not.
std::string native_load(JNIEnv* env, jstring path, jobject loader) {
  jclass rtc = env->FindClass("java/lang/Runtime");
  if (rtc == nullptr) {
    env->ExceptionClear();
    return "no java.lang.Runtime";
  }
  jmethodID m = env->GetStaticMethodID(
      rtc, "nativeLoad",
      "(Ljava/lang/String;Ljava/lang/ClassLoader;Ljava/lang/Class;)"
      "Ljava/lang/String;");
  std::string why;
  if (m == nullptr) {
    env->ExceptionClear();
    why = "no Runtime.nativeLoad";
  } else {
    auto err = static_cast<jstring>(
        env->CallStaticObjectMethod(rtc, m, path, loader, nullptr));
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      why = "Runtime.nativeLoad threw";
    } else if (err != nullptr) {
      why = utf(env, err);
      env->DeleteLocalRef(err);
    }
  }
  env->DeleteLocalRef(rtc);
  return why;
}

// ── android.app.NativeActivity ───────────────────────────────────────────────

jlong JNICALL NA_loadNativeCode(JNIEnv* env,
                                jobject clazz,
                                jstring jpath,
                                jstring jfunc,
                                jobject /*messageQueue*/,
                                jstring internal_dir,
                                jstring obb_dir,
                                jstring external_dir,
                                jint sdk,
                                jobject asset_manager,
                                jbyteArray saved,
                                jobject loader,
                                jstring /*libraryPath*/) {
  g_dl_error.clear();
  const std::string path = utf(env, jpath);
  const std::string func = utf(env, jfunc);
  if (std::string why = native_load(env, jpath, loader); !why.empty()) {
    g_dl_error = why;
    log::w(kTag, "{}: {}", path, why);
    return 0;
  }
  ndk::BionicRuntime* rt = ndk::BionicRuntime::get();
  if (rt == nullptr) {
    g_dl_error = "no bionic loader";
    return 0;
  }
  std::string err;
  void* lib = rt->load(path.c_str(), &err);
  if (lib == nullptr) {
    g_dl_error = err;
    return 0;
  }
  auto create =
      reinterpret_cast<void (*)(ANativeActivity*, void*, std::size_t)>(
          rt->symbol(lib, func.c_str()));
  if (create == nullptr) {
    g_dl_error = path + " has no " + func;
    log::w(kTag, "{}", g_dl_error);
    return 0;
  }
  {
    std::lock_guard<std::mutex> lk(g_bionic_mu);
    resolve(*rt, lib, "ANativeWindow_fromSurface",
            g_bionic.window_from_surface);
    resolve(*rt, lib, "ANativeWindow_release", g_bionic.window_release);
    resolve(*rt, lib, "AAssetManager_fromJava",
            g_bionic.asset_manager_from_java);
    resolve(*rt, lib, "acl_input_queue_create", g_bionic.queue_create);
    resolve(*rt, lib, "acl_input_queue_push", g_bionic.queue_push);
    resolve(*rt, lib, "acl_input_queue_destroy", g_bionic.queue_destroy);
    resolve(*rt, lib, "free", g_bionic.free);
  }
  JavaVM* vm = rt->wrapped_vm();
  if (vm == nullptr) {
    g_dl_error = "the bionic runtime has no wrapped JavaVM";
    return 0;
  }

  auto* code = new NativeCode;
  code->internal_path = utf(env, internal_dir);
  code->external_path = utf(env, external_dir);
  code->obb_path = utf(env, obb_dir);
  ANativeActivity& a = code->activity;
  a.callbacks = &code->callbacks;
  a.vm = vm;
  a.clazz = env->NewGlobalRef(clazz);
  a.internalDataPath = code->internal_path.c_str();
  a.externalDataPath = code->external_path.c_str();
  a.obbPath = code->obb_path.c_str();
  a.sdkVersion = sdk;

  std::vector<std::uint8_t> state;
  if (saved != nullptr) {
    state.resize(static_cast<std::size_t>(env->GetArrayLength(saved)));
    if (!state.empty())
      env->GetByteArrayRegion(saved, 0, static_cast<jsize>(state.size()),
                              reinterpret_cast<jbyte*>(state.data()));
  }
  auto from_java = g_bionic.asset_manager_from_java;
  in_bionic(env, code, [&] {
    if (from_java != nullptr && asset_manager != nullptr)
      a.assetManager = from_java(a.env, asset_manager);
    create(&a, state.empty() ? nullptr : state.data(), state.size());
  });
  log::i(kTag, "{}: {} ran", path, func);
  return static_cast<jlong>(reinterpret_cast<std::intptr_t>(code));
}

jstring JNICALL NA_getDlError(JNIEnv* env, jobject) {
  return env->NewStringUTF(g_dl_error.c_str());
}

void JNICALL NA_unloadNativeCode(JNIEnv* env, jobject, jlong handle) {
  NativeCode* code = code_of(handle);
  if (code == nullptr)
    return;
  in_bionic(env, code, [&] {
    if (code->callbacks.onDestroy != nullptr)
      code->callbacks.onDestroy(&code->activity);
  });
  env->DeleteGlobalRef(code->activity.clazz);
  delete code;
}

#define NA_CALLBACK(Name, Field)                                           \
  void JNICALL NA_##Name(JNIEnv* env, jobject, jlong h) {                  \
    NativeCode* code = code_of(h);                                         \
    if (code == nullptr || code->callbacks.Field == nullptr)               \
      return;                                                              \
    in_bionic(env, code, [&] { code->callbacks.Field(&code->activity); }); \
  }
NA_CALLBACK(onStart, onStart)
NA_CALLBACK(onResume, onResume)
NA_CALLBACK(onPause, onPause)
NA_CALLBACK(onStop, onStop)
NA_CALLBACK(onConfigurationChanged, onConfigurationChanged)
NA_CALLBACK(onLowMemory, onLowMemory)
#undef NA_CALLBACK

jbyteArray JNICALL NA_onSaveInstanceState(JNIEnv* env, jobject, jlong h) {
  NativeCode* code = code_of(h);
  if (code == nullptr || code->callbacks.onSaveInstanceState == nullptr)
    return nullptr;
  void* bytes = nullptr;
  std::size_t len = 0;
  in_bionic(env, code, [&] {
    bytes = code->callbacks.onSaveInstanceState(&code->activity, &len);
  });
  jbyteArray out = nullptr;
  if (bytes != nullptr && len > 0 && len < (1u << 30)) {
    out = env->NewByteArray(static_cast<jsize>(len));
    if (out != nullptr)
      env->SetByteArrayRegion(out, 0, static_cast<jsize>(len),
                              static_cast<const jbyte*>(bytes));
  }
  // The app allocated it with its own (bionic) malloc.
  if (bytes != nullptr && g_bionic.free != nullptr) {
    auto f = g_bionic.free;
    in_bionic(env, code, [&] { f(bytes); });
  }
  return out;
}

void JNICALL NA_onWindowFocusChanged(JNIEnv* env,
                                     jobject,
                                     jlong h,
                                     jboolean focused) {
  NativeCode* code = code_of(h);
  if (code == nullptr || code->callbacks.onWindowFocusChanged == nullptr)
    return;
  in_bionic(env, code, [&] {
    code->callbacks.onWindowFocusChanged(&code->activity, focused ? 1 : 0);
  });
}

void window_destroyed(JNIEnv* env, NativeCode* code) {
  if (code->window == nullptr)
    return;
  void* w = code->window;
  code->window = nullptr;
  auto release = g_bionic.window_release;
  in_bionic(env, code, [&] {
    if (code->callbacks.onNativeWindowDestroyed != nullptr)
      code->callbacks.onNativeWindowDestroyed(&code->activity, w);
    if (release != nullptr)
      release(w);
  });
}

void window_created(JNIEnv* env, NativeCode* code, jobject surface) {
  auto from_surface = g_bionic.window_from_surface;
  if (from_surface == nullptr)
    return;
  in_bionic(env, code, [&] {
    code->window = from_surface(code->activity.env, surface);
    if (code->window != nullptr &&
        code->callbacks.onNativeWindowCreated != nullptr)
      code->callbacks.onNativeWindowCreated(&code->activity, code->window);
  });
}

void JNICALL NA_onSurfaceCreated(JNIEnv* env,
                                 jobject,
                                 jlong h,
                                 jobject surface) {
  NativeCode* code = code_of(h);
  if (code == nullptr)
    return;
  window_destroyed(env, code);
  window_created(env, code, surface);
}

void JNICALL NA_onSurfaceChanged(JNIEnv* env,
                                 jobject,
                                 jlong h,
                                 jobject surface,
                                 jint /*format*/,
                                 jint w,
                                 jint ht) {
  NativeCode* code = code_of(h);
  if (code == nullptr)
    return;
  if (code->window == nullptr) {
    window_created(env, code, surface);
  } else if ((w != code->window_w || ht != code->window_h) &&
             code->window_w >= 0 &&
             code->callbacks.onNativeWindowResized != nullptr) {
    in_bionic(env, code, [&] {
      code->callbacks.onNativeWindowResized(&code->activity, code->window);
    });
  }
  code->window_w = w;
  code->window_h = ht;
}

void JNICALL NA_onSurfaceRedrawNeeded(JNIEnv* env,
                                      jobject,
                                      jlong h,
                                      jobject /*surface*/) {
  NativeCode* code = code_of(h);
  if (code == nullptr || code->window == nullptr ||
      code->callbacks.onNativeWindowRedrawNeeded == nullptr)
    return;
  in_bionic(env, code, [&] {
    code->callbacks.onNativeWindowRedrawNeeded(&code->activity, code->window);
  });
}

void JNICALL NA_onSurfaceDestroyed(JNIEnv* env, jobject, jlong h) {
  if (NativeCode* code = code_of(h))
    window_destroyed(env, code);
}

void JNICALL NA_onInputQueueCreated(JNIEnv* env,
                                    jobject,
                                    jlong h,
                                    jlong queue) {
  NativeCode* code = code_of(h);
  if (code == nullptr || queue == 0 ||
      code->callbacks.onInputQueueCreated == nullptr)
    return;
  in_bionic(env, code, [&] {
    code->callbacks.onInputQueueCreated(
        &code->activity, reinterpret_cast<void*>(static_cast<intptr_t>(queue)));
  });
}

void JNICALL NA_onInputQueueDestroyed(JNIEnv* env,
                                      jobject,
                                      jlong h,
                                      jlong queue) {
  NativeCode* code = code_of(h);
  if (code == nullptr || queue == 0 ||
      code->callbacks.onInputQueueDestroyed == nullptr)
    return;
  in_bionic(env, code, [&] {
    code->callbacks.onInputQueueDestroyed(
        &code->activity, reinterpret_cast<void*>(static_cast<intptr_t>(queue)));
  });
}

void JNICALL NA_onContentRectChanged(JNIEnv* env,
                                     jobject,
                                     jlong h,
                                     jint x,
                                     jint y,
                                     jint w,
                                     jint ht) {
  NativeCode* code = code_of(h);
  if (code == nullptr || code->callbacks.onContentRectChanged == nullptr)
    return;
  const ARect r{x, y, x + w, y + ht};
  in_bionic(env, code,
            [&] { code->callbacks.onContentRectChanged(&code->activity, &r); });
}

// ── android.view.InputQueue ──────────────────────────────────────────────────
// A queue lives in a4l's libandroid.so; these make one, put events in it and
// free it. A queue exists only once an app library brought libandroid.so.

void* bionic_call_create() {
  ndk::BionicRuntime* rt = ndk::BionicRuntime::get();
  auto create = g_bionic.queue_create;
  if (rt == nullptr || create == nullptr)
    return nullptr;
  void* q = nullptr;
  {
    ndk::BionicRuntime::RunScope scope(*rt);
    q = create();
  }
  return q;
}

jlong JNICALL IQ_nativeInit(JNIEnv*, jclass, jobject, jobject) {
  void* q = bionic_call_create();
  if (q == nullptr)
    log::w(kTag, "InputQueue: no queue (no NativeActivity library loaded)");
  return static_cast<jlong>(reinterpret_cast<std::intptr_t>(q));
}

void JNICALL IQ_nativeDispose(JNIEnv*, jclass, jlong ptr) {
  ndk::BionicRuntime* rt = ndk::BionicRuntime::get();
  auto destroy = g_bionic.queue_destroy;
  if (rt == nullptr || destroy == nullptr || ptr == 0)
    return;
  ndk::BionicRuntime::RunScope scope(*rt);
  destroy(reinterpret_cast<void*>(static_cast<std::intptr_t>(ptr)));
}

std::int64_t g_next_id = 1;

jlong push(jlong ptr, const acl_input_event& e) {
  ndk::BionicRuntime* rt = ndk::BionicRuntime::get();
  auto queue_push = g_bionic.queue_push;
  if (rt == nullptr || queue_push == nullptr || ptr == 0)
    return 0;
  {
    ndk::BionicRuntime::RunScope scope(*rt);
    queue_push(reinterpret_cast<void*>(static_cast<std::intptr_t>(ptr)), &e);
  }
  return g_next_id++;
}

struct EventMethods {
  bool ready = false;
  jmethodID key_action, key_flags, key_meta, key_device, key_source, key_code,
      key_scan, key_repeat, key_down, key_time;
  jmethodID m_action, m_flags, m_meta, m_buttons, m_edges, m_device, m_source,
      m_down, m_time, m_count, m_id, m_tool, m_x, m_y, m_pressure, m_size,
      m_touch_major, m_touch_minor, m_tool_major, m_tool_minor, m_orientation,
      m_raw_x, m_raw_y, m_x0, m_y0, m_x_prec, m_y_prec;
};
EventMethods g_ev;

bool event_methods(JNIEnv* env) {
  if (g_ev.ready)
    return true;
  jclass k = env->FindClass("android/view/KeyEvent");
  jclass m = env->FindClass("android/view/MotionEvent");
  if (k == nullptr || m == nullptr) {
    env->ExceptionClear();
    return false;
  }
  auto id = [&](jclass c, const char* n, const char* s) {
    return env->GetMethodID(c, n, s);
  };
  EventMethods& e = g_ev;
  e.key_action = id(k, "getAction", "()I");
  e.key_flags = id(k, "getFlags", "()I");
  e.key_meta = id(k, "getMetaState", "()I");
  e.key_device = id(k, "getDeviceId", "()I");
  e.key_source = id(k, "getSource", "()I");
  e.key_code = id(k, "getKeyCode", "()I");
  e.key_scan = id(k, "getScanCode", "()I");
  e.key_repeat = id(k, "getRepeatCount", "()I");
  e.key_down = id(k, "getDownTime", "()J");
  e.key_time = id(k, "getEventTime", "()J");
  e.m_action = id(m, "getAction", "()I");
  e.m_flags = id(m, "getFlags", "()I");
  e.m_meta = id(m, "getMetaState", "()I");
  e.m_buttons = id(m, "getButtonState", "()I");
  e.m_edges = id(m, "getEdgeFlags", "()I");
  e.m_device = id(m, "getDeviceId", "()I");
  e.m_source = id(m, "getSource", "()I");
  e.m_down = id(m, "getDownTime", "()J");
  e.m_time = id(m, "getEventTime", "()J");
  e.m_count = id(m, "getPointerCount", "()I");
  e.m_id = id(m, "getPointerId", "(I)I");
  e.m_tool = id(m, "getToolType", "(I)I");
  e.m_x = id(m, "getX", "(I)F");
  e.m_y = id(m, "getY", "(I)F");
  e.m_pressure = id(m, "getPressure", "(I)F");
  e.m_size = id(m, "getSize", "(I)F");
  e.m_touch_major = id(m, "getTouchMajor", "(I)F");
  e.m_touch_minor = id(m, "getTouchMinor", "(I)F");
  e.m_tool_major = id(m, "getToolMajor", "(I)F");
  e.m_tool_minor = id(m, "getToolMinor", "(I)F");
  e.m_orientation = id(m, "getOrientation", "(I)F");
  e.m_raw_x = id(m, "getRawX", "()F");
  e.m_raw_y = id(m, "getRawY", "()F");
  e.m_x0 = id(m, "getX", "()F");
  e.m_y0 = id(m, "getY", "()F");
  e.m_x_prec = id(m, "getXPrecision", "()F");
  e.m_y_prec = id(m, "getYPrecision", "()F");
  env->DeleteLocalRef(k);
  env->DeleteLocalRef(m);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return false;
  }
  e.ready = true;
  return true;
}

constexpr std::int64_t kNsPerMs = 1000000;

jlong JNICALL IQ_nativeSendKeyEvent(JNIEnv* env,
                                    jclass,
                                    jlong ptr,
                                    jobject ke,
                                    jboolean /*predispatch*/) {
  if (ke == nullptr || !event_methods(env))
    return 0;
  acl_input_event e{};
  e.type = 1;  // AINPUT_EVENT_TYPE_KEY
  e.action = env->CallIntMethod(ke, g_ev.key_action);
  e.flags = env->CallIntMethod(ke, g_ev.key_flags);
  e.meta_state = env->CallIntMethod(ke, g_ev.key_meta);
  e.device_id = env->CallIntMethod(ke, g_ev.key_device);
  e.source = env->CallIntMethod(ke, g_ev.key_source);
  e.key_code = env->CallIntMethod(ke, g_ev.key_code);
  e.scan_code = env->CallIntMethod(ke, g_ev.key_scan);
  e.repeat_count = env->CallIntMethod(ke, g_ev.key_repeat);
  e.down_time = env->CallLongMethod(ke, g_ev.key_down) * kNsPerMs;
  e.event_time = env->CallLongMethod(ke, g_ev.key_time) * kNsPerMs;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return 0;
  }
  return push(ptr, e);
}

jlong JNICALL IQ_nativeSendMotionEvent(JNIEnv* env,
                                       jclass,
                                       jlong ptr,
                                       jobject me) {
  if (me == nullptr || !event_methods(env))
    return 0;
  acl_input_event e{};
  e.type = 2;  // AINPUT_EVENT_TYPE_MOTION
  e.action = env->CallIntMethod(me, g_ev.m_action);
  e.flags = env->CallIntMethod(me, g_ev.m_flags);
  e.meta_state = env->CallIntMethod(me, g_ev.m_meta);
  e.button_state = env->CallIntMethod(me, g_ev.m_buttons);
  e.edge_flags = env->CallIntMethod(me, g_ev.m_edges);
  e.device_id = env->CallIntMethod(me, g_ev.m_device);
  e.source = env->CallIntMethod(me, g_ev.m_source);
  e.down_time = env->CallLongMethod(me, g_ev.m_down) * kNsPerMs;
  e.event_time = env->CallLongMethod(me, g_ev.m_time) * kNsPerMs;
  e.x_offset = env->CallFloatMethod(me, g_ev.m_raw_x) -
               env->CallFloatMethod(me, g_ev.m_x0);
  e.y_offset = env->CallFloatMethod(me, g_ev.m_raw_y) -
               env->CallFloatMethod(me, g_ev.m_y0);
  e.x_precision = env->CallFloatMethod(me, g_ev.m_x_prec);
  e.y_precision = env->CallFloatMethod(me, g_ev.m_y_prec);
  int n = env->CallIntMethod(me, g_ev.m_count);
  if (n > ACL_INPUT_MAX_POINTERS)
    n = ACL_INPUT_MAX_POINTERS;
  e.pointer_count = n < 0 ? 0 : n;
  for (jint i = 0; i < e.pointer_count; ++i) {
    acl_input_pointer& p = e.pointers[i];
    p.id = env->CallIntMethod(me, g_ev.m_id, i);
    p.tool_type = env->CallIntMethod(me, g_ev.m_tool, i);
    p.x = env->CallFloatMethod(me, g_ev.m_x, i);
    p.y = env->CallFloatMethod(me, g_ev.m_y, i);
    p.pressure = env->CallFloatMethod(me, g_ev.m_pressure, i);
    p.size = env->CallFloatMethod(me, g_ev.m_size, i);
    p.touch_major = env->CallFloatMethod(me, g_ev.m_touch_major, i);
    p.touch_minor = env->CallFloatMethod(me, g_ev.m_touch_minor, i);
    p.tool_major = env->CallFloatMethod(me, g_ev.m_tool_major, i);
    p.tool_minor = env->CallFloatMethod(me, g_ev.m_tool_minor, i);
    p.orientation = env->CallFloatMethod(me, g_ev.m_orientation, i);
  }
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return 0;
  }
  return push(ptr, e);
}

void register_on(JNIEnv* env,
                 const char* cls,
                 const JNINativeMethod* m,
                 int n) {
  jclass c = env->FindClass(cls);
  if (c == nullptr) {
    env->ExceptionClear();
    log::w(kTag, "{} not found", cls);
    return;
  }
  if (env->RegisterNatives(c, m, n) != JNI_OK) {
    env->ExceptionClear();
    log::w(kTag, "{}: RegisterNatives failed", cls);
  }
  env->DeleteLocalRef(c);
}

#define M(name, sig, fn) \
  {const_cast<char*>(name), const_cast<char*>(sig), reinterpret_cast<void*>(fn)}

}  // namespace

void register_native_activity_natives(JNIEnv* env) {
  static const JNINativeMethod kActivity[] = {
      M("loadNativeCode",
        "(Ljava/lang/String;Ljava/lang/String;Landroid/os/MessageQueue;"
        "Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;I"
        "Landroid/content/res/AssetManager;[BLjava/lang/ClassLoader;"
        "Ljava/lang/String;)J",
        NA_loadNativeCode),
      M("getDlError", "()Ljava/lang/String;", NA_getDlError),
      M("unloadNativeCode", "(J)V", NA_unloadNativeCode),
      M("onStartNative", "(J)V", NA_onStart),
      M("onResumeNative", "(J)V", NA_onResume),
      M("onSaveInstanceStateNative", "(J)[B", NA_onSaveInstanceState),
      M("onPauseNative", "(J)V", NA_onPause),
      M("onStopNative", "(J)V", NA_onStop),
      M("onConfigurationChangedNative", "(J)V", NA_onConfigurationChanged),
      M("onLowMemoryNative", "(J)V", NA_onLowMemory),
      M("onWindowFocusChangedNative", "(JZ)V", NA_onWindowFocusChanged),
      M("onSurfaceCreatedNative", "(JLandroid/view/Surface;)V",
        NA_onSurfaceCreated),
      M("onSurfaceChangedNative", "(JLandroid/view/Surface;III)V",
        NA_onSurfaceChanged),
      M("onSurfaceRedrawNeededNative", "(JLandroid/view/Surface;)V",
        NA_onSurfaceRedrawNeeded),
      M("onSurfaceDestroyedNative", "(J)V", NA_onSurfaceDestroyed),
      M("onInputQueueCreatedNative", "(JJ)V", NA_onInputQueueCreated),
      M("onInputQueueDestroyedNative", "(JJ)V", NA_onInputQueueDestroyed),
      M("onContentRectChangedNative", "(JIIII)V", NA_onContentRectChanged),
  };
  static const JNINativeMethod kQueue[] = {
      M("nativeInit",
        "(Ljava/lang/ref/WeakReference;Landroid/os/MessageQueue;)J",
        IQ_nativeInit),
      M("nativeSendKeyEvent", "(JLandroid/view/KeyEvent;Z)J",
        IQ_nativeSendKeyEvent),
      M("nativeSendMotionEvent", "(JLandroid/view/MotionEvent;)J",
        IQ_nativeSendMotionEvent),
      M("nativeDispose", "(J)V", IQ_nativeDispose),
  };
  register_on(env, "android/app/NativeActivity", kActivity,
              static_cast<int>(sizeof(kActivity) / sizeof(kActivity[0])));
  register_on(env, "android/view/InputQueue", kQueue,
              static_cast<int>(sizeof(kQueue) / sizeof(kQueue[0])));
}

#undef M

}  // namespace acl::runtime
