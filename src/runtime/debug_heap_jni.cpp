// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; what each size means is as android.os.Debug
// documents it (AOSP, Apache-2.0). No GPL-3.0 sources.
//
// android.os.Debug's native heap sizes, from the C library's own account of
// its allocator. An app samples them on a timer for its memory reports; with
// no native side each sample is an UnsatisfiedLinkError on that thread.
//
// And a process's memory use (getMemoryInfo, getPss), from the kernel's
// smaps_rollup. The kernel gives one total, which is reported as "other" with
// the Java and native heaps at zero: the totals an app reads are right, and
// nothing is put under a heap it may not belong to.
#include "runtime/debug_heap_jni.h"

#include <malloc.h>
#include <unistd.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <string>

namespace acl::runtime {
namespace {

template <typename Info>
NativeHeapSizes sizes_from(const Info& mi) noexcept {
  const auto arena = static_cast<std::uint64_t>(mi.arena);
  // Blocks the allocator mapped one by one, outside its arenas.
  const auto mapped = static_cast<std::uint64_t>(mi.hblkhd);
  NativeHeapSizes s;
  s.total = arena + mapped;
  s.allocated = static_cast<std::uint64_t>(mi.uordblks) + mapped;
  s.free = static_cast<std::uint64_t>(mi.fordblks);
  return s;
}

}  // namespace

NativeHeapSizes native_heap_sizes([[maybe_unused]] bool legacy) noexcept {
#if defined(__GLIBC__)
#if __GLIBC_PREREQ(2, 33)
  if (!legacy)
    return sizes_from(mallinfo2());
#endif
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
  return sizes_from(mallinfo());
#pragma GCC diagnostic pop
#else
  return {};
#endif
}

namespace {

jlong JNICALL native_heap_size(JNIEnv*, jclass) {
  return static_cast<jlong>(native_heap_sizes().total);
}

jlong JNICALL native_heap_allocated(JNIEnv*, jclass) {
  return static_cast<jlong>(native_heap_sizes().allocated);
}

jlong JNICALL native_heap_free(JNIEnv*, jclass) {
  return static_cast<jlong>(native_heap_sizes().free);
}

struct Rollup {
  const char* key;    // in smaps_rollup
  const char* field;  // in Debug.MemoryInfo
  long kb = 0;
};

// `pid`'s memory in KB, or false where it is gone or not ours to read.
bool read_rollup(long pid, std::array<Rollup, 9>& out) {
  out = {{{"Pss:", "otherPss"},
          {"Rss:", "otherRss"},
          {"Private_Dirty:", "otherPrivateDirty"},
          {"Shared_Dirty:", "otherSharedDirty"},
          {"Private_Clean:", "otherPrivateClean"},
          {"Shared_Clean:", "otherSharedClean"},
          {"Swap:", "otherSwappedOut"},
          {"SwapPss:", "otherSwappedOutPss"},
          {"", "otherSwappablePss"}}};
  const std::string path = "/proc/" + std::to_string(pid) + "/smaps_rollup";
  std::FILE* f = std::fopen(path.c_str(), "re");
  if (f == nullptr)
    return false;
  char line[256];
  bool any = false;
  while (std::fgets(line, sizeof line, f) != nullptr) {
    char key[64];
    long kb = 0;
    if (std::sscanf(line, "%63s %ld", key, &kb) != 2)
      continue;
    for (Rollup& r : out) {
      if (std::strcmp(key, r.key) == 0) {
        r.kb = kb;
        any = true;
      }
    }
  }
  std::fclose(f);
  return any;
}

jboolean JNICALL memory_info_of(JNIEnv* env, jclass, jint pid, jobject info) {
  std::array<Rollup, 9> r;
  if (info == nullptr || !read_rollup(pid, r))
    return JNI_FALSE;
  jclass c = env->GetObjectClass(info);
  for (const Rollup& e : r) {
    const jfieldID f = env->GetFieldID(c, e.field, "I");
    if (f == nullptr) {
      env->ExceptionClear();
      continue;
    }
    env->SetIntField(info, f, static_cast<jint>(e.kb));
  }
  const jfieldID swap = env->GetFieldID(c, "hasSwappedOutPss", "Z");
  if (swap != nullptr)
    env->SetBooleanField(info, swap, JNI_TRUE);
  else
    env->ExceptionClear();
  env->DeleteLocalRef(c);
  return JNI_TRUE;
}

void JNICALL memory_info(JNIEnv* env, jclass c, jobject info) {
  memory_info_of(env, c, static_cast<jint>(getpid()), info);
}

jlong JNICALL pss_of(JNIEnv* env,
                     jclass,
                     jint pid,
                     jlongArray uss_swap_rss,
                     jlongArray memtrack) {
  std::array<Rollup, 9> r;
  if (!read_rollup(pid, r))
    return 0;
  const jlong swap = r[7].kb;
  const jlong sizes[] = {r[2].kb + r[4].kb, swap, r[1].kb};
  if (uss_swap_rss != nullptr) {
    const jsize n = env->GetArrayLength(uss_swap_rss);
    env->SetLongArrayRegion(uss_swap_rss, 0, n < 3 ? n : 3, sizes);
  }
  const jlong none[4] = {};  // no memtrack here
  if (memtrack != nullptr) {
    const jsize n = env->GetArrayLength(memtrack);
    env->SetLongArrayRegion(memtrack, 0, n < 4 ? n : 4, none);
  }
  return r[0].kb + swap;  // swapped pages count, as on Android
}

jlong JNICALL pss_self(JNIEnv* env, jclass c) {
  return pss_of(env, c, static_cast<jint>(getpid()), nullptr, nullptr);
}

}  // namespace

void register_debug_heap_natives(JNIEnv* env) {
  jclass c = env->FindClass("android/os/Debug");
  if (c == nullptr) {
    env->ExceptionClear();
    return;
  }
  const JNINativeMethod methods[] = {
      {const_cast<char*>("getNativeHeapSize"), const_cast<char*>("()J"),
       reinterpret_cast<void*>(&native_heap_size)},
      {const_cast<char*>("getNativeHeapAllocatedSize"),
       const_cast<char*>("()J"),
       reinterpret_cast<void*>(&native_heap_allocated)},
      {const_cast<char*>("getNativeHeapFreeSize"), const_cast<char*>("()J"),
       reinterpret_cast<void*>(&native_heap_free)},
      {const_cast<char*>("getMemoryInfo"),
       const_cast<char*>("(Landroid/os/Debug$MemoryInfo;)V"),
       reinterpret_cast<void*>(&memory_info)},
      {const_cast<char*>("getMemoryInfo"),
       const_cast<char*>("(ILandroid/os/Debug$MemoryInfo;)Z"),
       reinterpret_cast<void*>(&memory_info_of)},
      {const_cast<char*>("getPss"), const_cast<char*>("()J"),
       reinterpret_cast<void*>(&pss_self)},
      {const_cast<char*>("getPss"), const_cast<char*>("(I[J[J)J"),
       reinterpret_cast<void*>(&pss_of)},
  };
  // One at a time: the host runtime may already have some of them.
  for (const JNINativeMethod& m : methods) {
    if (env->RegisterNatives(c, &m, 1) != JNI_OK)
      env->ExceptionClear();
  }
  env->DeleteLocalRef(c);
}

}  // namespace acl::runtime
