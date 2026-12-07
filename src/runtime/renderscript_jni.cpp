// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; android.renderscript's natives and constants
// as AOSP's frameworks/base/rs/java/android/renderscript (RenderScript.java,
// Element.java, Allocation.java, ScriptIntrinsicBlur.java; Apache-2.0) declare
// them, and android.graphics.Bitmap's public getPixels/setPixels. No GPL-3.0
// sources.
#include "runtime/renderscript_jni.h"

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "log/log.h"
#include "runtime/rs_blur.h"

namespace acl::runtime {
namespace {

constexpr std::string_view kTag = "acl.rs";

// Element.DataType ids (UNSIGNED_8 is 8), and their sizes in bytes.
int data_type_size(jlong type) {
  switch (type) {
    case 1:  // FLOAT_16
    case 5:  // SIGNED_16
    case 9:  // UNSIGNED_16
      return 2;
    case 2:   // FLOAT_32
    case 6:   // SIGNED_32
    case 10:  // UNSIGNED_32
      return 4;
    case 3:   // FLOAT_64
    case 7:   // SIGNED_64
    case 11:  // UNSIGNED_64
      return 8;
    case 4:   // SIGNED_8
    case 8:   // UNSIGNED_8
    case 12:  // BOOLEAN
      return 1;
    default:
      return 0;
  }
}
constexpr jlong kUnsigned8 = 8;
constexpr int kIntrinsicBlur = 5;  // ScriptIntrinsicBlur.create's id
constexpr int kUsageShared = 0x80;
constexpr int kMessageNone = 0;  // RS_MESSAGE_TO_CLIENT_NONE

struct Obj {
  virtual ~Obj() = default;
};
struct Context : Obj {
  std::mutex mu;
  std::condition_variable cv;
  bool to_client_closed = false;  // nContextDeinitToClient, or destroyed
};
struct Element : Obj {
  jlong type = 0;
  int vec = 1;
  int bytes() const {
    // A vector of three takes the room of four.
    return data_type_size(type) * (vec == 3 ? 4 : vec);
  }
};
struct Type : Obj {
  std::shared_ptr<Element> element;
  int x = 0, y = 0, z = 0;
  std::size_t cells() const {
    return static_cast<std::size_t>(x) * (y > 0 ? y : 1) * (z > 0 ? z : 1);
  }
};
struct Allocation : Obj {
  std::shared_ptr<Type> type;
  std::vector<std::uint8_t> data;
  jobject bitmap = nullptr;  // a global ref: an allocation that is a Bitmap's
};
struct Script : Obj {
  int intrinsic = 0;
  std::shared_ptr<Element> element;
  float radius = 5.0f;
  std::shared_ptr<Allocation> input;
};

std::mutex g_mu;
std::unordered_map<jlong, std::shared_ptr<Obj>> g_objs;
jlong g_next = 1;

jlong put(std::shared_ptr<Obj> o) {
  std::lock_guard<std::mutex> lk(g_mu);
  const jlong id = g_next++;
  g_objs.emplace(id, std::move(o));
  return id;
}
template <typename T>
std::shared_ptr<T> get(jlong id) {
  std::lock_guard<std::mutex> lk(g_mu);
  auto it = g_objs.find(id);
  return it == g_objs.end() ? nullptr
                            : std::dynamic_pointer_cast<T>(it->second);
}
std::shared_ptr<Obj> take(jlong id) {
  std::lock_guard<std::mutex> lk(g_mu);
  auto it = g_objs.find(id);
  if (it == g_objs.end())
    return nullptr;
  std::shared_ptr<Obj> o = std::move(it->second);
  g_objs.erase(it);
  return o;
}

void throw_rs(JNIEnv* env, const std::string& what) {
  if (env->ExceptionCheck())
    return;
  jclass c = env->FindClass("android/renderscript/RSRuntimeException");
  if (c == nullptr) {
    env->ExceptionClear();
    c = env->FindClass("java/lang/RuntimeException");
  }
  if (c != nullptr)
    env->ThrowNew(c, what.c_str());
}

// ── Bitmaps: Color ints through getPixels/setPixels, held here as Android
// keeps ARGB_8888 in memory (R, G, B, A bytes, premultiplied unless the Bitmap
// says not) or as ALPHA_8 (one byte). ──
struct BitmapSize {
  int width = 0, height = 0;
  bool premultiplied = true;
};
bool bitmap_size(JNIEnv* env, jobject bmp, BitmapSize* s) {
  jclass c = env->GetObjectClass(bmp);
  const jmethodID w = env->GetMethodID(c, "getWidth", "()I");
  const jmethodID h = env->GetMethodID(c, "getHeight", "()I");
  const jmethodID p = env->GetMethodID(c, "isPremultiplied", "()Z");
  env->DeleteLocalRef(c);
  if (w == nullptr || h == nullptr || p == nullptr) {
    env->ExceptionClear();
    return false;
  }
  s->width = env->CallIntMethod(bmp, w);
  s->height = env->CallIntMethod(bmp, h);
  s->premultiplied = env->CallBooleanMethod(bmp, p) == JNI_TRUE;
  return !env->ExceptionCheck() && s->width > 0 && s->height > 0;
}

// Whether `a` can hold `bmp`'s pixels: the same size, and 1 or 4 bytes a cell.
bool fits(JNIEnv* env, const Allocation& a, jobject bmp, BitmapSize* s) {
  if (bmp == nullptr || !bitmap_size(env, bmp, s))
    return false;
  const int bytes = a.type->element->bytes();
  return a.type->x == s->width &&
         (a.type->y > 0 ? a.type->y : 1) == s->height &&
         (bytes == 1 || bytes == 4) &&
         a.data.size() ==
             static_cast<std::size_t>(s->width) * s->height * bytes;
}

bool bitmap_to_allocation(JNIEnv* env, jobject bmp, Allocation& a) {
  BitmapSize s;
  if (!fits(env, a, bmp, &s))
    return false;
  const jsize n = s.width * s.height;
  jintArray px = env->NewIntArray(n);
  if (px == nullptr)
    return false;
  jclass c = env->GetObjectClass(bmp);
  const jmethodID get_pixels = env->GetMethodID(c, "getPixels", "([IIIIIII)V");
  env->DeleteLocalRef(c);
  if (get_pixels == nullptr) {
    env->DeleteLocalRef(px);
    return false;
  }
  env->CallVoidMethod(bmp, get_pixels, px, 0, s.width, 0, 0, s.width, s.height);
  if (env->ExceptionCheck()) {
    env->DeleteLocalRef(px);
    return false;
  }
  std::vector<jint> colors(static_cast<std::size_t>(n));
  env->GetIntArrayRegion(px, 0, n, colors.data());
  env->DeleteLocalRef(px);
  const bool four = a.type->element->bytes() == 4;
  for (jsize i = 0; i < n; ++i) {
    const auto v =
        static_cast<std::uint32_t>(colors[static_cast<std::size_t>(i)]);
    const std::uint32_t al = v >> 24;
    if (!four) {
      a.data[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(al);
      continue;
    }
    std::uint32_t r = (v >> 16) & 0xffu, g = (v >> 8) & 0xffu, b = v & 0xffu;
    if (s.premultiplied && al != 0xffu) {
      r = (r * al + 127u) / 255u;
      g = (g * al + 127u) / 255u;
      b = (b * al + 127u) / 255u;
    }
    std::uint8_t* p = a.data.data() + static_cast<std::size_t>(i) * 4;
    p[0] = static_cast<std::uint8_t>(r);
    p[1] = static_cast<std::uint8_t>(g);
    p[2] = static_cast<std::uint8_t>(b);
    p[3] = static_cast<std::uint8_t>(al);
  }
  return true;
}

bool allocation_to_bitmap(JNIEnv* env, const Allocation& a, jobject bmp) {
  BitmapSize s;
  if (!fits(env, a, bmp, &s))
    return false;
  const jsize n = s.width * s.height;
  const bool four = a.type->element->bytes() == 4;
  std::vector<jint> colors(static_cast<std::size_t>(n));
  for (jsize i = 0; i < n; ++i) {
    std::uint32_t r = 0, g = 0, b = 0, al = 0;
    if (four) {
      const std::uint8_t* p = a.data.data() + static_cast<std::size_t>(i) * 4;
      r = p[0];
      g = p[1];
      b = p[2];
      al = p[3];
      if (s.premultiplied && al != 0xffu) {
        if (al == 0u) {
          r = g = b = 0u;
        } else {
          r = std::min(255u, (r * 255u + al / 2u) / al);
          g = std::min(255u, (g * 255u + al / 2u) / al);
          b = std::min(255u, (b * 255u + al / 2u) / al);
        }
      }
    } else {
      al = a.data[static_cast<std::size_t>(i)];
    }
    colors[static_cast<std::size_t>(i)] =
        static_cast<jint>((al << 24) | (r << 16) | (g << 8) | b);
  }
  jintArray px = env->NewIntArray(n);
  if (px == nullptr)
    return false;
  env->SetIntArrayRegion(px, 0, n, colors.data());
  jclass c = env->GetObjectClass(bmp);
  const jmethodID set_pixels = env->GetMethodID(c, "setPixels", "([IIIIIII)V");
  env->DeleteLocalRef(c);
  if (set_pixels != nullptr)
    env->CallVoidMethod(bmp, set_pixels, px, 0, s.width, 0, 0, s.width,
                        s.height);
  env->DeleteLocalRef(px);
  return set_pixels != nullptr && !env->ExceptionCheck();
}

// ── Natives ──
void JNICALL n_init(JNIEnv*, jclass) {}
jint JNICALL n_pointer_size(JNIEnv*, jclass) {
  return static_cast<jint>(sizeof(void*));
}
jlong JNICALL n_device_create(JNIEnv*, jobject) {
  return put(std::make_shared<Obj>());
}
void JNICALL n_device_destroy(JNIEnv*, jobject, jlong dev) {
  take(dev);
}
void JNICALL n_device_set_config(JNIEnv*, jobject, jlong, jint, jint) {}
jint JNICALL n_context_get_user_message(JNIEnv*, jobject, jlong, jintArray) {
  return 0;
}
jstring JNICALL n_context_get_error_message(JNIEnv*, jobject, jlong) {
  return nullptr;
}
// The message thread waits here, as on Android, until the context stops
// talking to it: there are no messages to give it.
jint JNICALL n_context_peek_message(JNIEnv*, jobject, jlong con, jintArray) {
  if (auto c = get<Context>(con)) {
    std::unique_lock<std::mutex> lk(c->mu);
    c->cv.wait(lk, [&] { return c->to_client_closed; });
  }
  return kMessageNone;
}
void JNICALL n_context_init_to_client(JNIEnv*, jobject, jlong) {}
void JNICALL n_context_deinit_to_client(JNIEnv*, jobject, jlong con) {
  if (auto c = get<Context>(con)) {
    std::lock_guard<std::mutex> lk(c->mu);
    c->to_client_closed = true;
    c->cv.notify_all();
  }
}
jlong JNICALL n_context_create(JNIEnv*, jobject, jlong, jint, jint, jint) {
  log::i(kTag, "RenderScript context (a4l's own: ScriptIntrinsicBlur only)");
  return put(std::make_shared<Context>());
}
void JNICALL n_context_destroy(JNIEnv*, jobject, jlong con) {
  if (auto c = std::dynamic_pointer_cast<Context>(take(con))) {
    std::lock_guard<std::mutex> lk(c->mu);
    c->to_client_closed = true;
    c->cv.notify_all();
  }
}
void JNICALL n_context_set_cache_dir(JNIEnv*, jobject, jlong, jstring) {}
void JNICALL n_context_finish(JNIEnv*, jobject, jlong) {}  // work is done
void JNICALL n_context_set_priority(JNIEnv*, jobject, jlong, jint) {}
void JNICALL n_assign_name(JNIEnv*, jobject, jlong, jlong, jbyteArray) {}

void JNICALL n_obj_destroy(JNIEnv* env, jobject, jlong, jlong id) {
  std::shared_ptr<Obj> o = take(id);
  if (auto a = std::dynamic_pointer_cast<Allocation>(o); a && a->bitmap) {
    env->DeleteGlobalRef(a->bitmap);
    a->bitmap = nullptr;
  }
}

jlong JNICALL n_element_create(JNIEnv*,
                               jobject,
                               jlong,
                               jlong type,
                               jint,
                               jboolean,
                               jint vec) {
  auto e = std::make_shared<Element>();
  e->type = type;
  e->vec = vec;
  return put(e);
}

jlong JNICALL n_type_create(JNIEnv* env,
                            jobject,
                            jlong,
                            jlong eid,
                            jint x,
                            jint y,
                            jint z,
                            jboolean mips,
                            jboolean faces,
                            jint yuv) {
  auto e = get<Element>(eid);
  if (e == nullptr || x <= 0 || y < 0 || z < 0) {
    throw_rs(env, "a4l RenderScript: bad element or size for a Type");
    return 0;
  }
  if (mips || faces || yuv != 0) {
    throw_rs(env,
             "a4l RenderScript: mipmaps, cube faces and YUV types are "
             "not supported");
    return 0;
  }
  auto t = std::make_shared<Type>();
  t->element = e;
  t->x = x;
  t->y = y;
  t->z = z;
  return put(t);
}

std::shared_ptr<Allocation> make_allocation(JNIEnv* env, jlong tid) {
  auto t = get<Type>(tid);
  if (t == nullptr || t->element->bytes() == 0) {
    throw_rs(env,
             "a4l RenderScript: an Allocation of this element type is "
             "not supported");
    return nullptr;
  }
  const std::size_t size = t->cells() * t->element->bytes();
  if (size == 0 || size > (std::size_t{1} << 30)) {
    throw_rs(env, "a4l RenderScript: Allocation size out of range");
    return nullptr;
  }
  auto a = std::make_shared<Allocation>();
  a->type = t;
  a->data.assign(size, 0);
  return a;
}

jlong JNICALL n_allocation_create_typed(JNIEnv* env,
                                        jobject,
                                        jlong,
                                        jlong tid,
                                        jint,
                                        jint,
                                        jlong pointer) {
  if (pointer != 0) {
    throw_rs(env,
             "a4l RenderScript: an Allocation over a given pointer is "
             "not supported");
    return 0;
  }
  auto a = make_allocation(env, tid);
  return a ? put(a) : 0;
}

jlong create_from_bitmap(JNIEnv* env, jlong tid, jobject bmp, bool backed) {
  auto a = make_allocation(env, tid);
  if (a == nullptr)
    return 0;
  if (!bitmap_to_allocation(env, bmp, *a)) {
    throw_rs(env,
             "a4l RenderScript: the Bitmap does not fit the Allocation "
             "(only ARGB_8888 and ALPHA_8 are read)");
    return 0;
  }
  if (backed)
    a->bitmap = env->NewGlobalRef(bmp);
  return put(a);
}
jlong JNICALL n_allocation_create_from_bitmap(JNIEnv* env,
                                              jobject,
                                              jlong,
                                              jlong tid,
                                              jint,
                                              jobject bmp,
                                              jint) {
  return create_from_bitmap(env, tid, bmp, false);
}
// On Android the allocation is the Bitmap's memory. Here it is a copy, written
// back to the Bitmap each time a script writes it, and read from it again on
// syncAll(USAGE_SHARED).
jlong JNICALL n_allocation_create_bitmap_backed(JNIEnv* env,
                                                jobject,
                                                jlong,
                                                jlong tid,
                                                jint,
                                                jobject bmp,
                                                jint) {
  return create_from_bitmap(env, tid, bmp, true);
}

void JNICALL n_allocation_copy_to_bitmap(JNIEnv* env,
                                         jobject,
                                         jlong,
                                         jlong aid,
                                         jobject bmp) {
  auto a = get<Allocation>(aid);
  if (a == nullptr || !allocation_to_bitmap(env, *a, bmp))
    throw_rs(env, "a4l RenderScript: copyTo(Bitmap) failed");
}
void JNICALL n_allocation_copy_from_bitmap(JNIEnv* env,
                                           jobject,
                                           jlong,
                                           jlong aid,
                                           jobject bmp) {
  auto a = get<Allocation>(aid);
  if (a == nullptr || !bitmap_to_allocation(env, bmp, *a)) {
    throw_rs(env, "a4l RenderScript: copyFrom(Bitmap) failed");
    return;
  }
  if (a->bitmap != nullptr && !env->IsSameObject(a->bitmap, bmp))
    allocation_to_bitmap(env, *a, a->bitmap);
}
void JNICALL
n_allocation_sync_all(JNIEnv* env, jobject, jlong, jlong aid, jint src) {
  auto a = get<Allocation>(aid);
  if (a == nullptr || a->bitmap == nullptr)
    return;
  if ((src & kUsageShared) != 0)
    bitmap_to_allocation(env, a->bitmap, *a);
  else
    allocation_to_bitmap(env, *a, a->bitmap);
}

jlong JNICALL
n_script_intrinsic_create(JNIEnv* env, jobject, jlong, jint id, jlong eid) {
  auto e = get<Element>(eid);
  if (id != kIntrinsicBlur || e == nullptr || e->type != kUnsigned8 ||
      (e->vec != 1 && e->vec != 4)) {
    log::w(kTag, "RenderScript intrinsic {} asked for: a4l has only the blur",
           id);
    throw_rs(env, "a4l RenderScript: intrinsic " + std::to_string(id) +
                      " is not supported (only ScriptIntrinsicBlur on U8 "
                      "and U8_4)");
    return 0;
  }
  auto s = std::make_shared<Script>();
  s->intrinsic = id;
  s->element = e;
  return put(s);
}
void JNICALL
n_script_set_var_f(JNIEnv*, jobject, jlong, jlong sid, jint slot, jfloat v) {
  if (auto s = get<Script>(sid); s && slot == 0)
    s->radius = v;  // ScriptIntrinsicBlur.setRadius checks the range
}
void JNICALL
n_script_set_var_obj(JNIEnv*, jobject, jlong, jlong sid, jint slot, jlong v) {
  if (auto s = get<Script>(sid); s && slot == 1)
    s->input = get<Allocation>(v);  // setInput
}
void JNICALL n_script_for_each(JNIEnv* env,
                               jobject,
                               jlong,
                               jlong sid,
                               jint,
                               jlongArray,
                               jlong aout,
                               jbyteArray,
                               jintArray) {
  auto s = get<Script>(sid);
  auto out = get<Allocation>(aout);
  if (s == nullptr || out == nullptr || s->input == nullptr) {
    throw_rs(env, "a4l RenderScript: blur run with no input or output");
    return;
  }
  const Allocation& in = *s->input;
  const int bytes = in.type->element->bytes();
  if (out.get() == &in || out->type->x != in.type->x ||
      out->type->y != in.type->y || out->type->element->bytes() != bytes ||
      bytes != s->element->bytes()) {
    throw_rs(env,
             "a4l RenderScript: the blur's input and output must be "
             "distinct and of the same size and element");
    return;
  }
  const int h = in.type->y > 0 ? in.type->y : 1;
  if (!rs_blur(in.data.data(), out->data.data(), in.type->x, h, bytes,
               s->radius)) {
    throw_rs(env, "a4l RenderScript: blur failed");
    return;
  }
  if (out->bitmap != nullptr)
    allocation_to_bitmap(env, *out, out->bitmap);
}

#define M(n, sig, fn) \
  {const_cast<char*>(n), const_cast<char*>(sig), reinterpret_cast<void*>(fn)}
const JNINativeMethod kMethods[] = {
    M("_nInit", "()V", n_init),
    M("rsnSystemGetPointerSize", "()I", n_pointer_size),
    M("nDeviceCreate", "()J", n_device_create),
    M("nDeviceDestroy", "(J)V", n_device_destroy),
    M("nDeviceSetConfig", "(JII)V", n_device_set_config),
    M("nContextGetUserMessage", "(J[I)I", n_context_get_user_message),
    M("nContextGetErrorMessage",
      "(J)Ljava/lang/String;",
      n_context_get_error_message),
    M("nContextPeekMessage", "(J[I)I", n_context_peek_message),
    M("nContextInitToClient", "(J)V", n_context_init_to_client),
    M("nContextDeinitToClient", "(J)V", n_context_deinit_to_client),
    M("rsnContextCreate", "(JIII)J", n_context_create),
    M("rsnContextDestroy", "(J)V", n_context_destroy),
    M("rsnContextSetCacheDir",
      "(JLjava/lang/String;)V",
      n_context_set_cache_dir),
    M("rsnContextFinish", "(J)V", n_context_finish),
    M("rsnContextSetPriority", "(JI)V", n_context_set_priority),
    M("rsnAssignName", "(JJ[B)V", n_assign_name),
    M("rsnObjDestroy", "(JJ)V", n_obj_destroy),
    M("rsnElementCreate", "(JJIZI)J", n_element_create),
    M("rsnTypeCreate", "(JJIIIZZI)J", n_type_create),
    M("rsnAllocationCreateTyped", "(JJIIJ)J", n_allocation_create_typed),
    M("rsnAllocationCreateFromBitmap",
      "(JJILandroid/graphics/Bitmap;I)J",
      n_allocation_create_from_bitmap),
    M("rsnAllocationCreateBitmapBackedAllocation",
      "(JJILandroid/graphics/Bitmap;I)J",
      n_allocation_create_bitmap_backed),
    M("rsnAllocationCopyToBitmap",
      "(JJLandroid/graphics/Bitmap;)V",
      n_allocation_copy_to_bitmap),
    M("rsnAllocationCopyFromBitmap",
      "(JJLandroid/graphics/Bitmap;)V",
      n_allocation_copy_from_bitmap),
    M("rsnAllocationSyncAll", "(JJI)V", n_allocation_sync_all),
    M("rsnScriptIntrinsicCreate", "(JIJ)J", n_script_intrinsic_create),
    M("rsnScriptSetVarF", "(JJIF)V", n_script_set_var_f),
    M("rsnScriptSetVarObj", "(JJIJ)V", n_script_set_var_obj),
    M("rsnScriptForEach", "(JJI[JJ[B[I)V", n_script_for_each),
};
#undef M

}  // namespace

void register_renderscript_natives(JNIEnv* env) {
  jclass cls = env->FindClass("android/renderscript/RenderScript");
  if (cls == nullptr) {
    env->ExceptionClear();
    log::w(kTag,
           "android.renderscript.RenderScript not found; natives not "
           "registered");
    return;
  }
  // One at a time: a framework without one of them still gets the rest.
  int registered = 0;
  for (const JNINativeMethod& m : kMethods) {
    if (env->RegisterNatives(cls, &m, 1) == JNI_OK) {
      ++registered;
    } else {
      env->ExceptionClear();
      log::w(kTag, "RenderScript.{}{} not registered", m.name, m.signature);
    }
  }
  env->DeleteLocalRef(cls);
  log::i(kTag,
         "loadLibrary(rs_jni): {} of {} RenderScript natives registered "
         "(a4l's own; ScriptIntrinsicBlur only)",
         registered, std::size(kMethods));
}

}  // namespace acl::runtime
