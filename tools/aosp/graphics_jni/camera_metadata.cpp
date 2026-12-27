// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; the tags, their names and types are those of AOSP's
// libcamera_metadata (Apache-2.0), linked in. No GPL-3.0 sources.
//
// The natives of android.hardware.camera2.impl.CameraMetadataNative: a camera's
// characteristics, a capture's settings and its result, each a map from a tag
// to the values it has. The bytes are the ones the framework's marshalers read
// and write, in the host's byte order. There are no vendor tags, and nothing is
// sent to another process: a4l's camera service is in the app's own.
#include <jni.h>
#include <system/camera_metadata.h>

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "camera_metadata.h"

namespace {

struct Metadata {
  std::map<uint32_t, std::vector<uint8_t>> values;
};

// Java lets go of one object while another copies from it; neither is for long.
std::mutex g_mu;

void throw_new(JNIEnv* env, const char* cls, const char* what) {
  if (jclass c = env->FindClass(cls))
    env->ThrowNew(c, what);
}

Metadata* at(JNIEnv* env, jlong ptr) {
  if (ptr == 0) {
    throw_new(env, "java/lang/IllegalStateException",
              "Metadata object was already closed");
    return nullptr;
  }
  return reinterpret_cast<Metadata*>(ptr);
}

// A tag's type, or -1 with the exception Android throws.
int type_of(JNIEnv* env, jint tag) {
  const int type = get_camera_metadata_tag_type(static_cast<uint32_t>(tag));
  if (type < 0 || type >= NUM_TYPES) {
    throw_new(
        env, "java/lang/IllegalArgumentException",
        ("Tag (" + std::to_string(tag) + ") did not have a type").c_str());
    return -1;
  }
  return type;
}

// "android.control.aeMode" to its tag, for every tag there is.
const std::unordered_map<std::string, uint32_t>& names() {
  static const auto& all = *[] {
    auto* m = new std::unordered_map<std::string, uint32_t>();
    for (uint32_t s = 0; s < ANDROID_SECTION_COUNT; ++s)
      for (uint32_t t = camera_metadata_section_bounds[s][0];
           t < camera_metadata_section_bounds[s][1]; ++t) {
        const char* section = get_camera_metadata_section_name(t);
        const char* name = get_camera_metadata_tag_name(t);
        if (section != nullptr && name != nullptr)
          m->emplace(std::string(section) + '.' + name, t);
      }
    return m;
  }();
  return all;
}

jlong allocate(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(new Metadata());
}

jlong allocateCopy(JNIEnv* env, jclass, jlong from) {
  const Metadata* m = at(env, from);
  if (m == nullptr)
    return 0;
  std::lock_guard<std::mutex> lk(g_mu);
  return reinterpret_cast<jlong>(new Metadata(*m));
}

void update(JNIEnv* env, jclass, jlong to, jlong from) {
  Metadata* d = at(env, to);
  const Metadata* s = d != nullptr ? at(env, from) : nullptr;
  if (s == nullptr || s == d)
    return;
  std::lock_guard<std::mutex> lk(g_mu);
  for (const auto& [tag, bytes] : s->values)
    d->values[tag] = bytes;
}

void parcel(JNIEnv* env, jclass, jobject, jlong) {
  throw_new(env, "java/lang/UnsupportedOperationException",
            "a4l does not send camera metadata between processes");
}

void swap(JNIEnv* env, jclass, jlong a, jlong b) {
  Metadata* x = at(env, a);
  Metadata* y = x != nullptr ? at(env, b) : nullptr;
  if (y == nullptr || x == y)
    return;
  std::lock_guard<std::mutex> lk(g_mu);
  x->values.swap(y->values);
}

void setVendorId(JNIEnv*, jclass, jlong, jlong) {}

void close(JNIEnv*, jclass, jlong ptr) {
  std::lock_guard<std::mutex> lk(g_mu);
  delete reinterpret_cast<Metadata*>(ptr);
}

jint entryCount(JNIEnv* env, jclass, jlong ptr) {
  const Metadata* m = at(env, ptr);
  if (m == nullptr)
    return 0;
  std::lock_guard<std::mutex> lk(g_mu);
  return static_cast<jint>(m->values.size());
}

jboolean isEmpty(JNIEnv* env, jclass c, jlong ptr) {
  return entryCount(env, c, ptr) == 0 ? JNI_TRUE : JNI_FALSE;
}

// What the garbage collector is told the object holds.
jlong bufferSize(JNIEnv* env, jclass, jlong ptr) {
  const Metadata* m = at(env, ptr);
  if (m == nullptr)
    return 0;
  std::lock_guard<std::mutex> lk(g_mu);
  size_t n = sizeof(Metadata);
  for (const auto& [tag, bytes] : m->values)
    n += 64 + bytes.size();
  return static_cast<jlong>(n);
}

jbyteArray readValues(JNIEnv* env, jclass, jint tag, jlong ptr) {
  const Metadata* m = at(env, ptr);
  if (m == nullptr || type_of(env, tag) < 0)
    return nullptr;
  std::vector<uint8_t> bytes;
  {
    std::lock_guard<std::mutex> lk(g_mu);
    const auto it = m->values.find(static_cast<uint32_t>(tag));
    if (it == m->values.end())
      return nullptr;
    bytes = it->second;
  }
  const auto n = static_cast<jsize>(bytes.size());
  jbyteArray out = env->NewByteArray(n);
  if (out != nullptr)
    env->SetByteArrayRegion(out, 0, n,
                            reinterpret_cast<const jbyte*>(bytes.data()));
  return out;
}

// A null array takes the tag away.
void writeValues(JNIEnv* env, jclass, jint tag, jbyteArray src, jlong ptr) {
  Metadata* m = at(env, ptr);
  const int type = m != nullptr ? type_of(env, tag) : -1;
  if (type < 0)
    return;
  std::vector<uint8_t> bytes;
  if (src != nullptr) {
    bytes.resize(static_cast<size_t>(env->GetArrayLength(src)));
    if (bytes.size() % camera_metadata_type_size[type] != 0) {
      throw_new(env, "java/lang/IllegalArgumentException",
                "Src byte array was poorly formed");
      return;
    }
    env->GetByteArrayRegion(src, 0, static_cast<jsize>(bytes.size()),
                            reinterpret_cast<jbyte*>(bytes.data()));
  }
  std::lock_guard<std::mutex> lk(g_mu);
  if (src == nullptr)
    m->values.erase(static_cast<uint32_t>(tag));
  else
    m->values[static_cast<uint32_t>(tag)] = std::move(bytes);
}

void dump(JNIEnv*, jclass, jlong) {}

jobject allVendorKeys(JNIEnv*, jclass, jlong, jclass) {
  return nullptr;
}

jint tagFromKey(JNIEnv* env, jclass, jstring key, jlong) {
  const char* utf =
      key != nullptr ? env->GetStringUTFChars(key, nullptr) : nullptr;
  if (utf == nullptr) {
    if (env->ExceptionCheck() != JNI_TRUE)
      throw_new(env, "java/lang/NullPointerException", "key");
    return 0;
  }
  const std::string name = utf;
  env->ReleaseStringUTFChars(key, utf);
  const auto it = names().find(name);
  if (it != names().end())
    return static_cast<jint>(it->second);
  throw_new(env, "java/lang/IllegalArgumentException",
            ("Could not find tag for key '" + name + "')").c_str());
  return 0;
}

jint tagFromKeyLocal(JNIEnv* env, jclass c, jlong, jstring key) {
  return tagFromKey(env, c, key, 0);
}

jint typeFromTag(JNIEnv* env, jclass, jint tag, jlong) {
  return type_of(env, tag);
}

jint typeFromTagLocal(JNIEnv* env, jclass, jlong, jint tag) {
  return type_of(env, tag);
}

jint setupVendorTags(JNIEnv*, jclass) {
  return 0;
}

}  // namespace

void acl_register_camera_metadata(JNIEnv* env) {
  jclass cls =
      env->FindClass("android/hardware/camera2/impl/CameraMetadataNative");
  if (cls == nullptr) {
    env->ExceptionClear();
    return;
  }
#define N(name, sig, fn)                             \
  {                                                  \
    const_cast<char*>(name), const_cast<char*>(sig), \
        reinterpret_cast<void*>(fn)                  \
  }
  const JNINativeMethod methods[] = {
      N("nativeAllocate", "()J", allocate),
      N("nativeAllocateCopy", "(J)J", allocateCopy),
      N("nativeUpdate", "(JJ)V", update),
      N("nativeWriteToParcel", "(Landroid/os/Parcel;J)V", parcel),
      N("nativeReadFromParcel", "(Landroid/os/Parcel;J)V", parcel),
      N("nativeSwap", "(JJ)V", swap),
      N("nativeSetVendorId", "(JJ)V", setVendorId),
      N("nativeClose", "(J)V", close),
      N("nativeIsEmpty", "(J)Z", isEmpty),
      N("nativeGetEntryCount", "(J)I", entryCount),
      N("nativeGetBufferSize", "(J)J", bufferSize),
      N("nativeReadValues", "(IJ)[B", readValues),
      N("nativeWriteValues", "(I[BJ)V", writeValues),
      N("nativeDump", "(J)V", dump),
      N("nativeGetAllVendorKeys", "(JLjava/lang/Class;)Ljava/util/ArrayList;",
        allVendorKeys),
      N("nativeGetTagFromKeyLocal", "(JLjava/lang/String;)I", tagFromKeyLocal),
      N("nativeGetTypeFromTagLocal", "(JI)I", typeFromTagLocal),
      N("nativeGetTagFromKey", "(Ljava/lang/String;J)I", tagFromKey),
      N("nativeGetTypeFromTag", "(IJ)I", typeFromTag),
      N("nativeSetupGlobalVendorTagDescriptor", "()I", setupVendorTags),
  };
#undef N
  // One at a time: a framework of another version may lack one.
  for (const JNINativeMethod& m : methods)
    if (env->RegisterNatives(cls, &m, 1) != JNI_OK)
      env->ExceptionClear();
  env->DeleteLocalRef(cls);
}
