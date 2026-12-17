// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l. Name mangling per the public JNI spec (Oracle JNI
// 6, "Resolving Native Method Names"); native-method discovery via public
// java.lang.Class/java.lang.reflect.Method reflection (Android SDK docs). ART
// binding contract read from AOSP art/runtime/jni/java_vm_ext.cc (Apache-2.0).
// No GPL-3.0 sources.

#include "ndk/native_bind.h"

#if ACL_HAVE_JNI
#include <elf.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "log/log.h"
#include "ndk/bionic_runtime.h"
#include "ndk/lib_image.h"

namespace acl::ndk {
namespace {

constexpr std::string_view kTag = "acl.ndk";
constexpr jint kAccNative = 0x0100;

// JNI spec mangling: '.'/'/' -> '_', '_' -> "_1", ';' -> "_2", '[' -> "_3", and
// any other non-alphanumeric -> "_0xxxx" (the UTF-16 unit). Java identifiers
// here are ASCII in practice; a non-ASCII one would need real UTF-8 -> UTF-16
// decoding before the escape, so it is rejected (returns false) rather than
// mangled wrongly — a wrong name would silently fail to bind.
bool mangle(std::string_view s, std::string& out) {
  for (const char c : s) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9'))
      out += c;
    else if (c == '.' || c == '/')
      out += '_';
    else if (c == '_')
      out += "_1";
    else if (c == ';')
      out += "_2";
    else if (c == '[')
      out += "_3";
    else if (static_cast<unsigned char>(c) < 0x80) {
      char buf[8];
      std::snprintf(buf, sizeof buf, "_0%04x", static_cast<unsigned char>(c));
      out += buf;
    } else {
      return false;  // non-ASCII identifier: would need UTF-16 escapes; don't
                     // guess
    }
  }
  return true;
}

std::string jstring_to_utf8(JNIEnv* env, jstring s) {
  if (s == nullptr)
    return {};
  const char* c = env->GetStringUTFChars(s, nullptr);
  std::string out = c ? c : "";
  if (c)
    env->ReleaseStringUTFChars(s, c);
  return out;
}

// A JVM type descriptor for the java.lang.Class `type`, via Class.getName(),
// whose format is "int" | "[I" | "java.lang.String" | "[Ljava.lang.String;"
// (arrays already come back in descriptor form, just dot-separated).
std::string descriptor_of(JNIEnv* env,
                          jclass class_cls,
                          jmethodID get_name,
                          jobject type) {
  static constexpr struct {
    const char* name;
    const char* desc;
  } kPrimitives[] = {{"int", "I"},   {"boolean", "Z"}, {"byte", "B"},
                     {"char", "C"},  {"short", "S"},   {"long", "J"},
                     {"float", "F"}, {"double", "D"},  {"void", "V"}};
  (void)class_cls;
  auto name_str =
      reinterpret_cast<jstring>(env->CallObjectMethod(type, get_name));
  std::string name = jstring_to_utf8(env, name_str);
  if (name_str)
    env->DeleteLocalRef(name_str);
  for (const auto& p : kPrimitives)
    if (name == p.name)
      return p.desc;
  for (char& c : name)
    if (c == '.')
      c = '/';
  if (!name.empty() && name[0] == '[')
    return name;  // already a descriptor
  return "L" + name + ";";
}

}  // namespace

jclass loading_class(JNIEnv* env, jobject caller, jobject loader) {
  if (caller != nullptr)
    return reinterpret_cast<jclass>(env->NewLocalRef(caller));

  // Walk the Java stack for the frame that called System.loadLibrary. At this
  // point the stack is
  //   java.lang.Runtime.nativeLoad  <- us
  //   java.lang.Runtime.loadLibrary0
  //   java.lang.System.loadLibrary
  //   com.acl.ndktest.Main.<clinit> <- the first non-java.lang/dalvik.system
  //   frame: what we want
  auto give_up = [&](const char* why) -> jclass {
    if (env->ExceptionCheck())
      env->ExceptionClear();
    log::w(kTag, "bind-by-name: cannot identify the loading class ({})", why);
    return nullptr;
  };
  jclass thr_cls = env->FindClass("java/lang/Throwable");
  jclass ste_cls = env->FindClass("java/lang/StackTraceElement");
  if (thr_cls == nullptr || ste_cls == nullptr)
    return give_up("Throwable/StackTraceElement");
  jmethodID thr_init = env->GetMethodID(thr_cls, "<init>", "()V");
  jmethodID get_trace = env->GetMethodID(thr_cls, "getStackTrace",
                                         "()[Ljava/lang/StackTraceElement;");
  jmethodID ste_class_name =
      env->GetMethodID(ste_cls, "getClassName", "()Ljava/lang/String;");
  if (thr_init == nullptr || get_trace == nullptr || ste_class_name == nullptr)
    return give_up("methodIDs");
  jobject thr = env->NewObject(thr_cls, thr_init);
  if (thr == nullptr)
    return give_up("new Throwable");
  auto frames =
      reinterpret_cast<jobjectArray>(env->CallObjectMethod(thr, get_trace));
  env->DeleteLocalRef(thr);
  if (frames == nullptr)
    return give_up("getStackTrace");

  std::string found;
  const jsize n = env->GetArrayLength(frames);
  for (jsize i = 0; i < n && found.empty(); ++i) {
    jobject f = env->GetObjectArrayElement(frames, i);
    if (f == nullptr)
      continue;
    auto s =
        reinterpret_cast<jstring>(env->CallObjectMethod(f, ste_class_name));
    const std::string name = jstring_to_utf8(env, s);
    if (s)
      env->DeleteLocalRef(s);
    env->DeleteLocalRef(f);
    if (name.rfind("java.lang.", 0) == 0 ||
        name.rfind("dalvik.system.", 0) == 0)
      continue;
    found = name;
  }
  env->DeleteLocalRef(frames);
  if (found.empty())
    return give_up("no app frame on the stack");

  // Resolve through the ClassLoader we were handed. initialize=false: `found`
  // is mid-<clinit> (its static initializer is what called loadLibrary), and we
  // only need its declared methods.
  jclass cls_cls = env->FindClass("java/lang/Class");
  jmethodID for_name = env->GetStaticMethodID(
      cls_cls, "forName",
      "(Ljava/lang/String;ZLjava/lang/ClassLoader;)Ljava/lang/Class;");
  if (for_name == nullptr)
    return give_up("Class.forName");
  jstring jname = env->NewStringUTF(found.c_str());
  auto k = reinterpret_cast<jclass>(
      env->CallStaticObjectMethod(cls_cls, for_name, jname, JNI_FALSE, loader));
  env->DeleteLocalRef(jname);
  if (k == nullptr || env->ExceptionCheck())
    return give_up(found.c_str());
  return k;
}

int bind_class_natives(BionicRuntime& rt,
                       void* handle,
                       JNIEnv* env,
                       jclass klass) {
  if (handle == nullptr || klass == nullptr)
    return 0;
  auto fail = [&](const char* what) {
    if (env->ExceptionCheck())
      env->ExceptionClear();
    log::w(kTag, "bind-by-name: reflection failed ({})", what);
    return -1;
  };

  jclass class_cls = env->FindClass("java/lang/Class");
  jclass method_cls = env->FindClass("java/lang/reflect/Method");
  if (class_cls == nullptr || method_cls == nullptr)
    return fail("Class/Method");
  jmethodID cls_get_name =
      env->GetMethodID(class_cls, "getName", "()Ljava/lang/String;");
  // Not getDeclaredMethods: that resolves the types of every method, and throws
  // where one names a class that is not here. JNA's Native has methods that
  // take a java.awt.Component, and all its natives were left unbound.
  jmethodID cls_get_methods =
      env->GetMethodID(class_cls, "getDeclaredMethodsUnchecked",
                       "(Z)[Ljava/lang/reflect/Method;");
  jmethodID m_get_name =
      env->GetMethodID(method_cls, "getName", "()Ljava/lang/String;");
  jmethodID m_get_mods = env->GetMethodID(method_cls, "getModifiers", "()I");
  jmethodID m_get_params =
      env->GetMethodID(method_cls, "getParameterTypes", "()[Ljava/lang/Class;");
  jmethodID m_get_ret =
      env->GetMethodID(method_cls, "getReturnType", "()Ljava/lang/Class;");
  const jfieldID m_flags = env->GetFieldID(method_cls, "accessFlags", "I");
  if (m_flags == nullptr)
    return fail("accessFlags");
  if (cls_get_name == nullptr || cls_get_methods == nullptr ||
      m_get_name == nullptr || m_get_mods == nullptr ||
      m_get_params == nullptr || m_get_ret == nullptr)
    return fail("methodIDs");

  auto cls_name_str =
      reinterpret_cast<jstring>(env->CallObjectMethod(klass, cls_get_name));
  const std::string cls_name =
      jstring_to_utf8(env, cls_name_str);  // binary name: com.acl.X
  if (cls_name_str)
    env->DeleteLocalRef(cls_name_str);
  std::string mangled_cls;
  if (cls_name.empty() || !mangle(cls_name, mangled_cls))
    return fail("class name");

  auto methods = reinterpret_cast<jobjectArray>(
      env->CallObjectMethod(klass, cls_get_methods, JNI_FALSE));
  if (methods == nullptr)
    return fail("getDeclaredMethodsUnchecked");

  int bound = 0;
  const jsize n = env->GetArrayLength(methods);
  for (jsize i = 0; i < n; ++i) {
    jobject m = env->GetObjectArrayElement(methods, i);
    if (m == nullptr)
      continue;
    if ((env->CallIntMethod(m, m_get_mods) & kAccNative) == 0) {
      env->DeleteLocalRef(m);
      continue;
    }
    const bool critical =
        is_critical_native_flags(env->GetIntField(m, m_flags));
    auto m_name_str =
        reinterpret_cast<jstring>(env->CallObjectMethod(m, m_get_name));
    const std::string m_name = jstring_to_utf8(env, m_name_str);
    if (m_name_str)
      env->DeleteLocalRef(m_name_str);

    // Signature: "(" + each parameter descriptor + ")" + the return descriptor.
    auto params =
        reinterpret_cast<jobjectArray>(env->CallObjectMethod(m, m_get_params));
    if (env->ExceptionCheck()) {  // a type that is not here: cannot be called
      env->ExceptionClear();
      env->DeleteLocalRef(m);
      continue;
    }
    std::string args;
    if (params != nullptr) {
      const jsize np = env->GetArrayLength(params);
      for (jsize p = 0; p < np; ++p) {
        jobject t = env->GetObjectArrayElement(params, p);
        args += descriptor_of(env, class_cls, cls_get_name, t);
        env->DeleteLocalRef(t);
      }
      env->DeleteLocalRef(params);
    }
    jobject ret = env->CallObjectMethod(m, m_get_ret);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      env->DeleteLocalRef(m);
      continue;
    }
    const std::string sig =
        "(" + args + ")" + descriptor_of(env, class_cls, cls_get_name, ret);
    if (ret)
      env->DeleteLocalRef(ret);
    env->DeleteLocalRef(m);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      continue;
    }

    // A JNI_OnLoad binding is the app's explicit choice; never overwrite it by
    // name.
    if (rt.was_registered(env, klass, m_name.c_str(), sig.c_str()))
      continue;

    // Short name first; the long name (…__ + mangled arg descriptors) is what
    // the spec requires for an OVERLOADED native, so a .so with two natives of
    // the same name exports only long ones.
    std::string sym = "Java_" + mangled_cls + "_";
    std::string mangled_m;
    if (m_name.empty() || !mangle(m_name, mangled_m))
      continue;
    sym += mangled_m;
    void* tramp =
        rt.downcall_symbol(handle, sym.c_str(), sig.c_str(), critical);
    if (tramp == nullptr) {
      std::string mangled_args;
      if (!mangle(args, mangled_args))
        continue;
      const std::string long_sym = sym + "__" + mangled_args;
      tramp =
          rt.downcall_symbol(handle, long_sym.c_str(), sig.c_str(), critical);
    }
    if (tramp == nullptr)
      continue;  // not exported by name (e.g. bound via JNI_OnLoad, or absent)

    JNINativeMethod reg{const_cast<char*>(m_name.c_str()),
                        const_cast<char*>(sig.c_str()), tramp};
    if (env->RegisterNatives(klass, &reg, 1) == JNI_OK) {
      ++bound;
      log::i(kTag, "bind-by-name: {}.{}{} -> {}", cls_name, m_name, sig, sym);
    } else if (env->ExceptionCheck()) {
      env->ExceptionClear();
    }
  }
  env->DeleteLocalRef(methods);
  return bound;
}

namespace {

// Recover the binary class name from a demangled Java_* symbol tail (everything
// after "Java_"). The class/method boundary is the LAST bare '_' (a method's
// own '_' is escaped as "_1", so a '_' followed by 0-3 is an escape, never the
// boundary); the overload arg suffix "__…" is dropped. Returns "" when the
// shape isn't a plain class native (skip it).
std::string class_binary_name(const char* tail) {
  std::string s = tail;
  if (const auto p = s.find("__"); p != std::string::npos)
    s = s.substr(0, p);  // drop __argsig
  std::size_t boundary = std::string::npos;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '_')
      continue;
    const char nx = i + 1 < s.size() ? s[i + 1] : '\0';
    if (nx < '0' || nx > '3')
      boundary = i;  // bare separator (package or class/method)
  }
  if (boundary == std::string::npos)
    return "";  // no method component
  const std::string cls = s.substr(0, boundary);
  std::string out;
  for (std::size_t i = 0; i < cls.size(); ++i) {
    if (cls[i] != '_') {
      out += cls[i];
      continue;
    }
    const char nx = i + 1 < cls.size() ? cls[i + 1] : '\0';
    if (nx == '1') {
      out += '_';
      ++i;
    }  // escaped underscore
    else if (nx == '0') {
      // "_0xxxx": a character by its UTF-16 unit. A nested class's '$' is
      // "_00024" (LogManagerProvider$LogManagerImpl); it was taken for no
      // class, and the natives Microsoft's telemetry SDK declares there were
      // never bound. ASCII only, as mangle() writes it.
      unsigned unit = 0;
      if (i + 6 > cls.size())
        return "";
      for (std::size_t h = i + 2; h < i + 6; ++h) {
        const char d = cls[h];
        const int v = d >= '0' && d <= '9'   ? d - '0'
                      : d >= 'a' && d <= 'f' ? d - 'a' + 10
                      : d >= 'A' && d <= 'F' ? d - 'A' + 10
                                             : -1;
        if (v < 0)
          return "";
        unit = unit * 16 + static_cast<unsigned>(v);
      }
      if (unit == 0 || unit >= 0x80)
        return "";
      out += static_cast<char>(unit);
      i += 5;
    } else if (nx >= '2' && nx <= '3')
      return "";  // ';'/'[' in a class name: not ours
    else
      out += '.';  // package separator
  }
  return out;
}

// Walk a .so's ELF .dynsym for exported (defined) Java_* FUNC symbols and
// collect the distinct classes they belong to (binary names), and the names of
// the libraries it depends on (DT_NEEDED). The .so is trusted (a4l's own bionic
// linker just loaded it); still bounds-check the section table so a truncated
// file can't fault us.
void read_so(const char* so_path,
             std::set<std::string>& classes,
             std::vector<std::string>& needed) {
  const std::optional<LibImage> image = LibImage::open(so_path);
  if (!image || image->size() < sizeof(Elf64_Ehdr))
    return;
  const std::size_t size = image->size();
  const char* base = reinterpret_cast<const char*>(image->data());
  const auto& eh = *reinterpret_cast<const Elf64_Ehdr*>(base);
  if (std::memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 ||
      eh.e_ident[EI_CLASS] != ELFCLASS64 || eh.e_shoff == 0 ||
      eh.e_shoff + static_cast<std::uint64_t>(eh.e_shnum) * sizeof(Elf64_Shdr) >
          size)
    return;
  const auto* sh = reinterpret_cast<const Elf64_Shdr*>(base + eh.e_shoff);
  for (int i = 0; i < eh.e_shnum; ++i) {
    const bool dynamic = sh[i].sh_type == SHT_DYNAMIC;
    if ((sh[i].sh_type != SHT_DYNSYM && !dynamic) || sh[i].sh_entsize == 0 ||
        sh[i].sh_link >= eh.e_shnum)
      continue;
    if (sh[i].sh_offset + sh[i].sh_size > size)
      continue;
    const Elf64_Shdr& str = sh[sh[i].sh_link];
    if (str.sh_offset >= size)
      continue;
    if (dynamic) {
      const auto* dyn =
          reinterpret_cast<const Elf64_Dyn*>(base + sh[i].sh_offset);
      const std::size_t count = sh[i].sh_size / sizeof(Elf64_Dyn);
      const std::size_t max = size - str.sh_offset;
      for (std::size_t k = 0; k < count && dyn[k].d_tag != DT_NULL; ++k) {
        if (dyn[k].d_tag != DT_NEEDED || dyn[k].d_un.d_val >= max)
          continue;
        const char* name = base + str.sh_offset + dyn[k].d_un.d_val;
        needed.emplace_back(name, ::strnlen(name, max - dyn[k].d_un.d_val));
      }
      continue;
    }
    const auto* syms =
        reinterpret_cast<const Elf64_Sym*>(base + sh[i].sh_offset);
    const std::size_t n = sh[i].sh_size / sh[i].sh_entsize;
    const char* strtab = base + str.sh_offset;
    const std::size_t strmax = size - str.sh_offset;
    for (std::size_t k = 0; k < n; ++k) {
      if (syms[k].st_shndx == SHN_UNDEF)
        continue;  // must be defined here
      if (ELF64_ST_TYPE(syms[k].st_info) != STT_FUNC)
        continue;
      if (syms[k].st_name >= strmax)
        continue;
      const char* name = strtab + syms[k].st_name;
      if (std::strncmp(name, "Java_", 5) != 0)
        continue;
      if (std::string cls = class_binary_name(name + 5); !cls.empty())
        classes.insert(std::move(cls));
    }
  }
}

// The dependencies whose natives are bound already. Several of an app's
// libraries may depend on one that has all the natives; it is bound once. A
// path is enough to tell it by: Android lets one class loader open a library.
std::mutex g_bound_deps_mtx;
std::set<std::string> g_bound_deps;

// The classes `so_path` has natives for, and those of the app's own libraries
// it depends on, directly or not: the ones beside it. ART finds a native method
// in either, as dlsym() on a library's handle searches what it depends on.
// `deps` gets the dependencies read, for g_bound_deps once they are bound.
std::set<std::string> java_native_classes(const std::string& so_path,
                                          std::set<std::string>& deps) {
  std::set<std::string> classes;
  const auto slash = so_path.rfind('/');
  const std::string dir =
      slash == std::string::npos ? "" : so_path.substr(0, slash + 1);
  std::vector<std::string> todo{so_path};
  while (!todo.empty()) {
    const std::string path = std::move(todo.back());
    todo.pop_back();
    std::vector<std::string> needed;
    read_so(path.c_str(), classes, needed);
    for (const std::string& name : needed) {
      if (dir.empty() || name.empty() || name.find('/') != std::string::npos)
        continue;
      const std::string dep = dir + name;
      if (dep == so_path ||
          (is_archive_path(dep) ? !LibImage::open(dep)
                                : ::access(dep.c_str(), R_OK) != 0))
        continue;  // a system library
      {
        std::lock_guard<std::mutex> lk(g_bound_deps_mtx);
        if (g_bound_deps.count(dep) != 0)
          continue;
      }
      if (deps.insert(dep).second)
        todo.push_back(dep);
    }
  }
  return classes;
}

}  // namespace

int bind_lib_natives(BionicRuntime& rt,
                     void* handle,
                     JNIEnv* env,
                     jobject loader,
                     const char* so_path) {
  if (handle == nullptr || loader == nullptr || so_path == nullptr)
    return 0;
  std::set<std::string> deps;
  const std::set<std::string> classes = java_native_classes(so_path, deps);
  if (classes.empty())
    return 0;

  // ClassLoader.loadClass(name): loads (+links) WITHOUT running <clinit> —
  // RegisterNatives needs the class defined, not initialized, so this can't
  // trigger app side effects.
  jclass loader_cls = env->GetObjectClass(loader);
  jmethodID load_class =
      loader_cls != nullptr
          ? env->GetMethodID(loader_cls, "loadClass",
                             "(Ljava/lang/String;)Ljava/lang/Class;")
          : nullptr;
  if (load_class == nullptr) {
    if (loader_cls)
      env->DeleteLocalRef(loader_cls);
    return 0;
  }

  int total = 0;
  for (const std::string& name : classes) {
    jstring jn = env->NewStringUTF(name.c_str());
    auto klass =
        reinterpret_cast<jclass>(env->CallObjectMethod(loader, load_class, jn));
    env->DeleteLocalRef(jn);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      klass = nullptr;
    }  // not this loader's class
    if (klass == nullptr)
      continue;
    if (const int n = bind_class_natives(rt, handle, env, klass); n > 0)
      total += n;
    env->DeleteLocalRef(klass);
  }
  env->DeleteLocalRef(loader_cls);
  // Only now: a second library with the same dependency, loading on another
  // thread meanwhile, binds it itself and does not go on without it.
  std::lock_guard<std::mutex> lk(g_bound_deps_mtx);
  g_bound_deps.merge(deps);
  return total;
}

}  // namespace acl::ndk
#endif  // ACL_HAVE_JNI
