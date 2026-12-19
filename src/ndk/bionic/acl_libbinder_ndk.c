// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l (#570). The API and the bytes in a parcel are the
// NDK's (frameworks/native/libs/binder/ndk, AOSP, Apache-2.0). No GPL-3.0
// sources.
//
// libbinder_ndk.so for an app's native code. There is no Binder driver here and
// no second implementation of one: an AParcel is an android.os.Parcel and an
// AIBinder an android.os.IBinder, reached through JNI. An object made here is a
// NativeBinder in Java, so it crosses to Java and, over a4l's BinderLink, to
// other processes as any Binder does.
//
// What only the platform and its modules may call (AServiceManager_*,
// ABinderProcess_*, stability) is not here.
// binder_parcel.h uses char16_t and leaves it to C to have it.
// clang-format off
#include <uchar.h>
// clang-format on
#include <android/binder_ibinder.h>
#include <android/binder_ibinder_jni.h>
#include <android/binder_parcel.h>
#include <android/binder_parcel_jni.h>
#include <android/binder_status.h>
#include <android/log.h>
#include <jni.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TAG "acl.binder"
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, TAG, __VA_ARGS__)
#define EXPORT __attribute__((visibility("default")))
#define EXTENSION_TRANSACTION 0x5f455854  // '_EXT', IBinder.h
#define ALLOWED_FLAGS (FLAG_ONEWAY | 0x20 /* FLAG_CLEAR_BUF */)

struct AIBinder_Class {
  char* descriptor;
  jstring jdescriptor;  // global
  AIBinder_Class_onCreate on_create;
  AIBinder_Class_onDestroy on_destroy;
  AIBinder_Class_onTransact on_transact;
  AIBinder_onDump on_dump;
  bool header;
};

struct AIBinder {
  atomic_int strong;  // AIBinder_incStrong, and one for the Java object
  atomic_int memory;  // one for all of `strong`, one for each AIBinder_Weak
  _Atomic(const AIBinder_Class*) clazz;
  bool local;      // made by AIBinder_new here
  void* user;      // local
  jweak java;      // local: its NativeBinder, where there is one; g_lock
  AIBinder* ext;   // local: AIBinder_setExtension; g_lock
  jobject target;  // not local: the IBinder, a global reference
  jint hash;       // not local: its identity hash, to find it by
  AIBinder* next;  // not local: in g_proxies
};

struct AIBinder_Weak {
  AIBinder* binder;
};

struct AParcel {
  jobject java;      // global
  bool owned;        // obtained here, to be recycled
  AIBinder* binder;  // whose transaction it is for; not a reference
};

struct AStatus {
  binder_exception_t exception;
  int32_t code;  // service specific, or the binder_status_t
  char* message;
};

struct AIBinder_DeathRecipient {
  AIBinder_DeathRecipient_onBinderDied on_died;
  AIBinder_DeathRecipient_onBinderUnlinked on_unlinked;
};

typedef struct Link {
  jlong id;
  AIBinder_DeathRecipient* recipient;
  AIBinder_DeathRecipient_onBinderDied on_died;
  AIBinder_DeathRecipient_onBinderUnlinked on_unlinked;
  void* cookie;
  jobject target;  // global
  jobject death;   // global
  struct Link* next;
} Link;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static AIBinder* g_proxies;
static Link* g_links;
static jlong g_next_link = 1;

static _Atomic(JavaVM*) g_vm;
static pthread_key_t g_detach;    // set on a thread attached here
static pthread_key_t g_handling;  // how many calls the thread is answering

static struct {
  jclass native, parcel, binder;
  jmethodID make, native_of, is_remote, transact, read_fd, write_fd, hash_of,
      dump, link, unlink;
  jmethodID obtain, recycle, pos, set_pos, avail, size, set_size, append;
  jmethodID r_int, r_long, r_float, r_double, r_string, r_binder;
  jmethodID w_int, w_long, w_float, w_double, w_string, w_binder, token;
  jmethodID c_bytes, c_ints, c_longs, w_bytes, w_ints, w_longs, marshal,
      unmarshal;
  jmethodID descriptor, ping, alive, calling_uid, calling_pid;
} J;

// ---- The Java side ----------------------------------------------------------

static void detach(void* unused) {
  (void)unused;
  JavaVM* vm = atomic_load(&g_vm);
  if (vm != NULL)
    (*vm)->DetachCurrentThread(vm);
}

// The thread's environment; a thread Java does not know is attached until it
// ends. NULL where the runtime has not handed over its VM.
static JNIEnv* env_of(void) {
  JavaVM* vm = atomic_load(&g_vm);
  if (vm == NULL)
    return NULL;
  JNIEnv* env = NULL;
  if ((*vm)->GetEnv(vm, (void**)&env, JNI_VERSION_1_6) == JNI_OK)
    return env;
  if ((*vm)->AttachCurrentThreadAsDaemon(vm, &env, NULL) != JNI_OK)
    return NULL;
  pthread_setspecific(g_detach, env);
  return env;
}

// Whether the last call threw; nothing stays pending.
static bool threw(JNIEnv* env) {
  if (!(*env)->ExceptionCheck(env))
    return false;
  (*env)->ExceptionClear(env);
  return true;
}

static jint j_transact(JNIEnv*, jclass, jlong, jint, jobject, jobject);
static void j_dump(JNIEnv*, jclass, jlong, jint, jobjectArray);
static void j_release(JNIEnv*, jclass, jlong);
static jobject j_extension(JNIEnv*, jclass, jlong);
static void j_died(JNIEnv*, jclass, jlong);

// Called by a4l's loader (BionicRuntime::load_library) on the thread that loads
// an app's library, whose Java caller's class loader is the one to find
// NativeBinder with.
EXPORT void acl_binder_ndk_init(JavaVM* vm) {
  if (atomic_load(&g_vm) != NULL)
    return;
  JNIEnv* env = NULL;
  if ((*vm)->GetEnv(vm, (void**)&env, JNI_VERSION_1_6) != JNI_OK)
    return;
  pthread_mutex_lock(&g_lock);
  if (atomic_load(&g_vm) != NULL) {
    pthread_mutex_unlock(&g_lock);
    return;
  }
  jclass n = (*env)->FindClass(env, "org/acl/internal/NativeBinder");
  jclass p = n ? (*env)->FindClass(env, "android/os/Parcel") : NULL;
  jclass b = p ? (*env)->FindClass(env, "android/os/Binder") : NULL;
  jclass i = b ? (*env)->FindClass(env, "android/os/IBinder") : NULL;
  bool ok = i != NULL;
#define B "Landroid/os/IBinder;"
#define P "Landroid/os/Parcel;"
#define S "Ljava/lang/String;"
#define SM(f, c, name, sig) \
  ok = ok && (J.f = (*env)->GetStaticMethodID(env, c, name, sig)) != NULL
#define M(f, c, name, sig) \
  ok = ok && (J.f = (*env)->GetMethodID(env, c, name, sig)) != NULL
  SM(make, n, "make", "(J" S "Z)" B);
  SM(native_of, n, "nativeOf", "(" B ")J");
  SM(is_remote, n, "isRemote", "(" B ")Z");
  SM(transact, n, "transact", "(" B "I" P P "I)I");
  SM(read_fd, n, "readFd", "(" P ")I");
  SM(write_fd, n, "writeFd", "(" P "I)V");
  SM(hash_of, n, "hashOf", "(" B ")I");
  SM(dump, n, "dump", "(" B "I[" S ")V");
  SM(link, n, "link", "(" B "J)Ljava/lang/Object;");
  SM(unlink, n, "unlink", "(" B "Ljava/lang/Object;)V");
  SM(obtain, p, "obtain", "()" P);
  M(recycle, p, "recycle", "()V");
  M(pos, p, "dataPosition", "()I");
  M(set_pos, p, "setDataPosition", "(I)V");
  M(avail, p, "dataAvail", "()I");
  M(size, p, "dataSize", "()I");
  M(set_size, p, "setDataSize", "(I)V");
  M(append, p, "appendFrom", "(" P "II)V");
  M(r_int, p, "readInt", "()I");
  M(r_long, p, "readLong", "()J");
  M(r_float, p, "readFloat", "()F");
  M(r_double, p, "readDouble", "()D");
  M(r_string, p, "readString", "()" S);
  M(r_binder, p, "readStrongBinder", "()" B);
  M(w_int, p, "writeInt", "(I)V");
  M(w_long, p, "writeLong", "(J)V");
  M(w_float, p, "writeFloat", "(F)V");
  M(w_double, p, "writeDouble", "(D)V");
  M(w_string, p, "writeString", "(" S ")V");
  M(w_binder, p, "writeStrongBinder", "(" B ")V");
  M(token, p, "writeInterfaceToken", "(" S ")V");
  M(c_bytes, p, "createByteArray", "()[B");
  M(c_ints, p, "createIntArray", "()[I");
  M(c_longs, p, "createLongArray", "()[J");
  M(w_bytes, p, "writeByteArray", "([B)V");
  M(w_ints, p, "writeIntArray", "([I)V");
  M(w_longs, p, "writeLongArray", "([J)V");
  M(marshal, p, "marshall", "()[B");
  M(unmarshal, p, "unmarshall", "([BII)V");
  M(descriptor, i, "getInterfaceDescriptor", "()" S);
  M(ping, i, "pingBinder", "()Z");
  M(alive, i, "isBinderAlive", "()Z");
  SM(calling_uid, b, "getCallingUid", "()I");
  SM(calling_pid, b, "getCallingPid", "()I");
  if (ok) {
    const JNINativeMethod natives[] = {
        {"nTransact", "(JI" P P ")I", (void*)j_transact},
        {"nDump", "(JI[" S ")V", (void*)j_dump},
        {"nRelease", "(J)V", (void*)j_release},
        {"nExtension", "(J)" B, (void*)j_extension},
        {"nDied", "(J)V", (void*)j_died},
    };
    ok = (*env)->RegisterNatives(env, n, natives, 5) == JNI_OK;
  }
#undef SM
#undef M
#undef B
#undef P
#undef S
  ok = ok && pthread_key_create(&g_detach, detach) == 0 &&
       pthread_key_create(&g_handling, NULL) == 0;
  if (ok) {
    J.native = (*env)->NewGlobalRef(env, n);
    J.parcel = (*env)->NewGlobalRef(env, p);
    J.binder = (*env)->NewGlobalRef(env, b);
    atomic_store(&g_vm, vm);
  } else {
    threw(env);
    LOGW("libbinder_ndk: not set up, native Binder calls fail");
  }
  pthread_mutex_unlock(&g_lock);
}

// ---- Strings: UTF-8 here, UTF-16 in a parcel
// ---------------------------------

// `n` bytes as UTF-16; what is not UTF-8 becomes U+FFFD. Local reference or
// NULL.
static jstring to_java(JNIEnv* env, const char* s, size_t n) {
  jchar* out = malloc((n + 1) * sizeof(jchar));  // never longer than its UTF-8
  if (out == NULL)
    return NULL;
  size_t w = 0;
  for (size_t i = 0; i < n;) {
    const unsigned char c = (unsigned char)s[i];
    const int more = c < 0x80         ? 0
                     : (c >> 5) == 6  ? 1
                     : (c >> 4) == 14 ? 2
                     : (c >> 3) == 30 ? 3
                                      : -1;
    uint32_t cp = more == 0 ? c : more > 0 ? c & (0x3fu >> more) : 0xfffd;
    int got = 0;
    while (got < more && i + 1 + (size_t)got < n &&
           ((unsigned char)s[i + 1 + (size_t)got] & 0xc0) == 0x80) {
      cp = cp << 6 | ((unsigned char)s[i + 1 + (size_t)got] & 0x3f);
      got++;
    }
    static const uint32_t least[] = {0, 0x80, 0x800, 0x10000};
    if (more > 0 &&
        (got < more || cp < least[more] || cp > 0x10ffff || (cp >> 11) == 0x1b))
      cp = 0xfffd;
    i += 1 + (size_t)got;
    if (cp >= 0x10000) {
      out[w++] = (jchar)(0xd800 + ((cp - 0x10000) >> 10));
      out[w++] = (jchar)(0xdc00 + ((cp - 0x10000) & 0x3ff));
    } else {
      out[w++] = (jchar)cp;
    }
  }
  jstring j = (*env)->NewString(env, out, (jsize)w);
  free(out);
  if (threw(env))
    return NULL;
  return j;
}

// The UTF-8 of `n` UTF-16 units, written where `out` is not NULL. Its length.
static size_t utf8_of(const jchar* s, size_t n, char* out) {
  size_t w = 0;
  for (size_t i = 0; i < n; i++) {
    uint32_t c = s[i];
    if ((c >> 10) == 0x36 && i + 1 < n && (s[i + 1] >> 10) == 0x37)
      c = 0x10000 + ((c & 0x3ff) << 10) + (s[++i] & 0x3ff);
    else if ((c >> 11) == 0x1b)
      c = 0xfffd;
    const int more = c < 0x80 ? 0 : c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
    if (out != NULL) {
      static const unsigned char lead[] = {0, 0xc0, 0xe0, 0xf0};
      out[w] = (char)(lead[more] | (c >> (6 * more)));
      for (int k = 1; k <= more; k++)
        out[w + (size_t)k] = (char)(0x80 | ((c >> (6 * (more - k))) & 0x3f));
    }
    w += 1 + (size_t)more;
  }
  return w;
}

// Gives `allocate` the length with the terminator and fills what it made.
static binder_status_t give_string(JNIEnv* env,
                                   jstring j,
                                   void* data,
                                   AParcel_stringAllocator allocate) {
  const jsize n = (*env)->GetStringLength(env, j);
  const jchar* u = (*env)->GetStringChars(env, j, NULL);
  if (u == NULL) {
    threw(env);
    return STATUS_NO_MEMORY;
  }
  binder_status_t st = STATUS_OK;
  const size_t len = utf8_of(u, (size_t)n, NULL);
  char* out = NULL;
  if (len >= INT32_MAX)
    st = STATUS_BAD_VALUE;
  else if (!allocate(data, (int32_t)len + 1, &out) || out == NULL)
    st = STATUS_NO_MEMORY;
  else {
    utf8_of(u, (size_t)n, out);
    out[len] = '\0';
  }
  (*env)->ReleaseStringChars(env, j, u);
  return st;
}

static bool alloc_plain(void* data, int32_t n, char** out) {
  if (n < 0)
    return true;
  *out = *(char**)data = malloc((size_t)n);
  return *out != NULL;
}

static char* copy_string(const char* s) {
  return s != NULL ? strdup(s) : NULL;
}

// ---- AIBinder
// ----------------------------------------------------------------

static void drop_memory(AIBinder* b) {
  if (atomic_fetch_sub(&b->memory, 1) == 1)
    free(b);
}

static bool promote(AIBinder* b) {
  int n = atomic_load(&b->strong);
  while (n > 0)
    if (atomic_compare_exchange_weak(&b->strong, &n, n + 1))
      return true;
  return false;
}

static AIBinder* new_binder(void) {
  AIBinder* b = calloc(1, sizeof(*b));
  if (b != NULL) {
    atomic_init(&b->strong, 1);
    atomic_init(&b->memory, 1);
  }
  return b;
}

EXPORT void AIBinder_incStrong(AIBinder* b) {
  if (b != NULL)
    atomic_fetch_add(&b->strong, 1);
}

EXPORT void AIBinder_decStrong(AIBinder* b) {
  if (b == NULL || atomic_fetch_sub(&b->strong, 1) != 1)
    return;
  JNIEnv* env = env_of();
  if (b->local) {
    const AIBinder_Class* c = atomic_load(&b->clazz);
    c->on_destroy(b->user);
    if (env != NULL && b->java != NULL)
      (*env)->DeleteWeakGlobalRef(env, b->java);
    AIBinder_decStrong(b->ext);
  } else {
    pthread_mutex_lock(&g_lock);
    for (AIBinder** p = &g_proxies; *p != NULL; p = &(*p)->next) {
      if (*p == b) {
        *p = b->next;
        break;
      }
    }
    pthread_mutex_unlock(&g_lock);
    if (env != NULL)
      (*env)->DeleteGlobalRef(env, b->target);
  }
  drop_memory(b);
}

EXPORT int32_t AIBinder_debugGetRefCount(AIBinder* b) {
  return b != NULL ? atomic_load(&b->strong) : -1;
}

// The object as Java has it, a local reference. The caller holds a strong
// reference on `b`.
static jobject java_of(JNIEnv* env, AIBinder* b) {
  if (b == NULL)
    return NULL;
  if (!b->local)
    return (*env)->NewLocalRef(env, b->target);
  pthread_mutex_lock(&g_lock);
  jobject j = b->java != NULL ? (*env)->NewLocalRef(env, b->java) : NULL;
  pthread_mutex_unlock(&g_lock);
  if (j != NULL)
    return j;
  // Made with the lock free, since Java may collect garbage meanwhile and run
  // j_release.
  const AIBinder_Class* c = atomic_load(&b->clazz);
  AIBinder_incStrong(b);  // the Java object's, given back by j_release
  jobject made =
      (*env)->CallStaticObjectMethod(env, J.native, J.make, (jlong)(intptr_t)b,
                                     c->jdescriptor, (jboolean)c->header);
  if (threw(env) || made == NULL) {
    AIBinder_decStrong(b);
    return NULL;
  }
  jweak weak = (*env)->NewWeakGlobalRef(env, made), old = NULL;
  pthread_mutex_lock(&g_lock);
  j = b->java != NULL ? (*env)->NewLocalRef(env, b->java) : NULL;
  if (j == NULL) {
    old = b->java;
    b->java = weak;
    weak = NULL;
  }
  pthread_mutex_unlock(&g_lock);
  if (weak != NULL)
    (*env)->DeleteWeakGlobalRef(env, weak);
  if (old != NULL)
    (*env)->DeleteWeakGlobalRef(env, old);
  if (j == NULL)
    return made;
  (*env)->DeleteLocalRef(env, made);  // another thread was first
  return j;
}

// The AIBinder for what Java has, with one strong reference for the caller. The
// same object gives the same pointer for as long as anyone holds it.
static AIBinder* from_java(JNIEnv* env, jobject j) {
  if (j == NULL)
    return NULL;
  AIBinder* b = (AIBinder*)(intptr_t)(*env)->CallStaticLongMethod(
      env, J.native, J.native_of, j);
  if (threw(env))
    return NULL;
  if (b != NULL) {  // `j` holds a strong reference
    AIBinder_incStrong(b);
    return b;
  }
  const jint hash = (*env)->CallStaticIntMethod(env, J.native, J.hash_of, j);
  AIBinder* made = new_binder();
  if (threw(env) || made == NULL) {
    free(made);
    return NULL;
  }
  made->hash = hash;
  made->target = (*env)->NewGlobalRef(env, j);
  if (made->target == NULL) {
    threw(env);
    free(made);
    return NULL;
  }
  pthread_mutex_lock(&g_lock);
  for (b = g_proxies; b != NULL; b = b->next)
    if (b->hash == hash && (*env)->IsSameObject(env, b->target, j) &&
        promote(b))
      break;
  if (b == NULL) {
    made->next = g_proxies;
    g_proxies = made;
  }
  pthread_mutex_unlock(&g_lock);
  if (b == NULL)
    return made;
  (*env)->DeleteGlobalRef(env, made->target);
  free(made);
  return b;
}

EXPORT AIBinder_Class* AIBinder_Class_define(
    const char* descriptor,
    AIBinder_Class_onCreate on_create,
    AIBinder_Class_onDestroy on_destroy,
    AIBinder_Class_onTransact on_transact) {
  JNIEnv* env = env_of();
  if (env == NULL || !descriptor || !on_create || !on_destroy || !on_transact)
    return NULL;
  AIBinder_Class* c = calloc(1, sizeof(*c));
  jstring j = c != NULL ? to_java(env, descriptor, strlen(descriptor)) : NULL;
  if (j != NULL) {
    c->descriptor = strdup(descriptor);
    c->jdescriptor = (*env)->NewGlobalRef(env, j);
    (*env)->DeleteLocalRef(env, j);
  }
  if (c == NULL || c->descriptor == NULL || c->jdescriptor == NULL) {
    threw(env);
    free(c);
    return NULL;
  }
  c->on_create = on_create;
  c->on_destroy = on_destroy;
  c->on_transact = on_transact;
  c->header = true;
  return c;
}

EXPORT void AIBinder_Class_setOnDump(AIBinder_Class* c,
                                     AIBinder_onDump on_dump) {
  c->on_dump = on_dump;
}
EXPORT void AIBinder_Class_disableInterfaceTokenHeader(AIBinder_Class* c) {
  c->header = false;
}
EXPORT const char* AIBinder_Class_getDescriptor(const AIBinder_Class* c) {
  return c->descriptor;
}

EXPORT AIBinder* AIBinder_new(const AIBinder_Class* c, void* args) {
  if (c == NULL)
    return NULL;
  AIBinder* b = new_binder();
  if (b == NULL)
    return NULL;
  b->local = true;
  atomic_init(&b->clazz, c);
  b->user = c->on_create(args);
  return b;
}

EXPORT bool AIBinder_isRemote(const AIBinder* b) {
  JNIEnv* env = b != NULL && !b->local ? env_of() : NULL;
  return env != NULL &&
         (*env)->CallStaticBooleanMethod(env, J.native, J.is_remote,
                                         b->target) &&
         !threw(env);
}

EXPORT bool AIBinder_isAlive(const AIBinder* b) {
  if (b == NULL)
    return false;
  JNIEnv* env = b->local ? NULL : env_of();
  return b->local ||
         (env != NULL && (*env)->CallBooleanMethod(env, b->target, J.alive) &&
          !threw(env));
}

EXPORT binder_status_t AIBinder_ping(AIBinder* b) {
  if (b == NULL)
    return STATUS_UNEXPECTED_NULL;
  if (b->local)
    return STATUS_OK;
  JNIEnv* env = env_of();
  const bool ok =
      env != NULL && (*env)->CallBooleanMethod(env, b->target, J.ping);
  return env != NULL && !threw(env) && ok ? STATUS_OK : STATUS_DEAD_OBJECT;
}

EXPORT binder_status_t AIBinder_dump(AIBinder* b,
                                     int fd,
                                     const char** args,
                                     uint32_t n) {
  if (b == NULL || (args == NULL && n > 0))
    return STATUS_UNEXPECTED_NULL;
  if (b->local) {
    const AIBinder_onDump on_dump = atomic_load(&b->clazz)->on_dump;
    return on_dump != NULL ? on_dump(b, fd, args, n) : STATUS_OK;
  }
  JNIEnv* env = env_of();
  if (env == NULL || (*env)->PushLocalFrame(env, 8) != 0)
    return STATUS_NO_INIT;
  jclass string = (*env)->FindClass(env, "java/lang/String");
  jobjectArray a =
      string ? (*env)->NewObjectArray(env, (jsize)n, string, NULL) : NULL;
  for (uint32_t i = 0; a != NULL && i < n; i++) {
    jstring s = args[i] != NULL ? to_java(env, args[i], strlen(args[i])) : NULL;
    (*env)->SetObjectArrayElement(env, a, (jsize)i, s);
    (*env)->DeleteLocalRef(env, s);
  }
  if (a != NULL)
    (*env)->CallStaticVoidMethod(env, J.native, J.dump, b->target, (jint)fd, a);
  const bool failed = threw(env) || a == NULL;
  (*env)->PopLocalFrame(env, NULL);
  return failed ? STATUS_FAILED_TRANSACTION : STATUS_OK;
}

EXPORT uid_t AIBinder_getCallingUid(void) {
  JNIEnv* env = env_of();
  const jint v =
      env ? (*env)->CallStaticIntMethod(env, J.binder, J.calling_uid) : 0;
  return env == NULL || threw(env) ? getuid() : (uid_t)v;
}
EXPORT pid_t AIBinder_getCallingPid(void) {
  JNIEnv* env = env_of();
  const jint v =
      env ? (*env)->CallStaticIntMethod(env, J.binder, J.calling_pid) : 0;
  return env == NULL || threw(env) ? getpid() : (pid_t)v;
}
EXPORT bool AIBinder_isHandlingTransaction(void) {
  return atomic_load(&g_vm) != NULL && pthread_getspecific(g_handling) != NULL;
}

EXPORT bool AIBinder_associateClass(AIBinder* b, const AIBinder_Class* c) {
  if (b == NULL || c == NULL)
    return false;
  const AIBinder_Class* has = atomic_load(&b->clazz);
  if (has != NULL) {
    if (has != c)
      LOGW("associateClass: '%s' asked for, the object has the class '%s'%s",
           c->descriptor, has->descriptor,
           strcmp(c->descriptor, has->descriptor) == 0
               ? " of another definition"
               : "");
    return has == c;
  }
  JNIEnv* env = env_of();
  if (env == NULL)
    return false;
  jstring d = (*env)->CallObjectMethod(env, b->target, J.descriptor);
  char* name = NULL;
  if (!threw(env) && d != NULL)
    give_string(env, d, &name, alloc_plain);
  (*env)->DeleteLocalRef(env, d);
  const bool same = name != NULL && strcmp(name, c->descriptor) == 0;
  if (!same)
    LOGW("associateClass: '%s' asked for, the object is '%s'", c->descriptor,
         name ? name : "gone");
  free(name);
  return same &&
         (atomic_compare_exchange_strong(&b->clazz, &has, c) || has == c);
}

EXPORT const AIBinder_Class* AIBinder_getClass(AIBinder* b) {
  return b != NULL ? atomic_load(&b->clazz) : NULL;
}
EXPORT void* AIBinder_getUserData(AIBinder* b) {
  return b != NULL ? b->user : NULL;
}

EXPORT AIBinder_Weak* AIBinder_Weak_new(AIBinder* b) {
  AIBinder_Weak* w = b != NULL ? malloc(sizeof(*w)) : NULL;
  if (w != NULL) {
    w->binder = b;
    atomic_fetch_add(&b->memory, 1);
  }
  return w;
}
EXPORT void AIBinder_Weak_delete(AIBinder_Weak* w) {
  if (w != NULL)
    drop_memory(w->binder);
  free(w);
}
EXPORT AIBinder* AIBinder_Weak_promote(AIBinder_Weak* w) {
  return w != NULL && promote(w->binder) ? w->binder : NULL;
}
EXPORT AIBinder_Weak* AIBinder_Weak_clone(const AIBinder_Weak* w) {
  return w != NULL ? AIBinder_Weak_new(w->binder) : NULL;
}
EXPORT bool AIBinder_lt(const AIBinder* a, const AIBinder* b) {
  return (uintptr_t)a < (uintptr_t)b;
}
EXPORT bool AIBinder_Weak_lt(const AIBinder_Weak* a, const AIBinder_Weak* b) {
  return AIBinder_lt(a != NULL ? a->binder : NULL,
                     b != NULL ? b->binder : NULL);
}

EXPORT AIBinder* AIBinder_fromJavaBinder(JNIEnv* env, jobject j) {
  return env_of() != NULL ? from_java(env, j) : NULL;
}
EXPORT jobject AIBinder_toJavaBinder(JNIEnv* env, AIBinder* b) {
  return env_of() != NULL ? java_of(env, b) : NULL;
}

// ---- Transactions
// --------------------------------------------------------------

static AParcel* wrap_parcel(JNIEnv* env, jobject j, bool owned, AIBinder* b) {
  AParcel* p = j != NULL ? malloc(sizeof(*p)) : NULL;
  if (p == NULL)
    return NULL;
  p->java = (*env)->NewGlobalRef(env, j);
  p->owned = owned;
  p->binder = b;
  if (p->java == NULL) {
    threw(env);
    free(p);
    return NULL;
  }
  return p;
}

static AParcel* obtain(JNIEnv* env, AIBinder* b) {
  jobject j = (*env)->CallStaticObjectMethod(env, J.parcel, J.obtain);
  if (threw(env))
    return NULL;
  AParcel* p = wrap_parcel(env, j, true, b);
  (*env)->DeleteLocalRef(env, j);
  return p;
}

EXPORT AParcel* AParcel_create(void) {
  JNIEnv* env = env_of();
  return env != NULL ? obtain(env, NULL) : NULL;
}

EXPORT void AParcel_delete(AParcel* p) {
  if (p == NULL)
    return;
  JNIEnv* env = env_of();
  if (env != NULL) {
    if (p->owned) {
      (*env)->CallVoidMethod(env, p->java, J.recycle);
      threw(env);
    }
    (*env)->DeleteGlobalRef(env, p->java);
  }
  free(p);
}

EXPORT AParcel* AParcel_fromJavaParcel(JNIEnv* env, jobject j) {
  return env_of() != NULL ? wrap_parcel(env, j, false, NULL) : NULL;
}

EXPORT binder_status_t AIBinder_prepareTransaction(AIBinder* b, AParcel** in) {
  if (b == NULL || in == NULL)
    return STATUS_UNEXPECTED_NULL;
  const AIBinder_Class* c = atomic_load(&b->clazz);
  if (c == NULL)
    return STATUS_INVALID_OPERATION;
  JNIEnv* env = env_of();
  AParcel* p = env != NULL ? obtain(env, b) : NULL;
  if (p == NULL)
    return STATUS_NO_MEMORY;
  if (c->header) {
    (*env)->CallVoidMethod(env, p->java, J.token, c->jdescriptor);
    if (threw(env)) {
      AParcel_delete(p);
      return STATUS_UNKNOWN_ERROR;
    }
  }
  *in = p;
  return STATUS_OK;
}

static binder_status_t transact(JNIEnv* env,
                                AIBinder* b,
                                jint code,
                                AParcel* in,
                                AParcel** out,
                                binder_flags_t flags) {
  AParcel* reply = obtain(env, b);
  jobject target = reply != NULL ? java_of(env, b) : NULL;
  binder_status_t st = STATUS_NO_MEMORY;
  if (target != NULL) {
    st = (*env)->CallStaticIntMethod(env, J.native, J.transact, target, code,
                                     in->java, reply->java, (jint)flags);
    if (threw(env))
      st = STATUS_UNKNOWN_ERROR;
    (*env)->DeleteLocalRef(env, target);
  }
  if (st != STATUS_OK) {
    AParcel_delete(reply);
    reply = NULL;
  }
  *out = reply;
  return st;
}

EXPORT binder_status_t AIBinder_transact(AIBinder* b,
                                         transaction_code_t code,
                                         AParcel** in,
                                         AParcel** out,
                                         binder_flags_t flags) {
  if (in == NULL)
    return STATUS_UNEXPECTED_NULL;
  AParcel* data = *in;  // taken, whatever comes of the call
  *in = NULL;
  JNIEnv* env = env_of();
  binder_status_t st;
  if (code < FIRST_CALL_TRANSACTION || code > LAST_CALL_TRANSACTION)
    st = STATUS_UNKNOWN_TRANSACTION;
  else if ((flags & ~(binder_flags_t)ALLOWED_FLAGS) != 0)
    st = STATUS_BAD_VALUE;
  else if (b == NULL || data == NULL || out == NULL)
    st = STATUS_UNEXPECTED_NULL;
  else if (data->binder != b)
    st = STATUS_BAD_VALUE;
  else if (env == NULL)
    st = STATUS_NO_INIT;
  else
    st = transact(env, b, (jint)code, data, out, flags);
  AParcel_delete(data);
  return st;
}

static jint j_transact(JNIEnv* env,
                       jclass k,
                       jlong ptr,
                       jint code,
                       jobject data,
                       jobject reply) {
  (void)env;
  (void)k;
  AIBinder* b = (AIBinder*)(intptr_t)ptr;
  // The references last as long as the call: no global ones to make.
  AParcel in = {data, false, b}, out = {reply, false, b};
  const intptr_t depth = (intptr_t)pthread_getspecific(g_handling);
  pthread_setspecific(g_handling, (void*)(depth + 1));
  const binder_status_t st = atomic_load(&b->clazz)->on_transact(
      b, (transaction_code_t)code, &in, &out);
  pthread_setspecific(g_handling, (void*)depth);
  return st;
}

static void j_release(JNIEnv* env, jclass k, jlong ptr) {
  (void)env;
  (void)k;
  AIBinder_decStrong((AIBinder*)(intptr_t)ptr);
}

static void j_dump(JNIEnv* env,
                   jclass k,
                   jlong ptr,
                   jint fd,
                   jobjectArray args) {
  (void)k;
  const jsize n = (*env)->GetArrayLength(env, args);
  char** a = calloc((size_t)n + 1, sizeof(*a));
  if (a == NULL)
    return;
  bool ok = true;
  for (jsize i = 0; i < n && ok; i++) {
    jstring s = (*env)->GetObjectArrayElement(env, args, i);
    ok = s != NULL ? give_string(env, s, &a[i], alloc_plain) == STATUS_OK
                   : (a[i] = strdup("")) != NULL;
    (*env)->DeleteLocalRef(env, s);
  }
  if (ok)
    AIBinder_dump((AIBinder*)(intptr_t)ptr, fd, (const char**)a, (uint32_t)n);
  for (jsize i = 0; i < n; i++)
    free(a[i]);
  free(a);
}

// ---- Extensions
// ------------------------------------------------------------------

EXPORT binder_status_t AIBinder_setExtension(AIBinder* b, AIBinder* ext) {
  if (b == NULL || ext == NULL)
    return STATUS_UNEXPECTED_NULL;
  if (!b->local)
    return STATUS_INVALID_OPERATION;
  AIBinder_incStrong(ext);
  pthread_mutex_lock(&g_lock);
  AIBinder* old = b->ext;
  b->ext = ext;
  pthread_mutex_unlock(&g_lock);
  AIBinder_decStrong(old);
  return STATUS_OK;
}

static AIBinder* local_extension(AIBinder* b) {
  pthread_mutex_lock(&g_lock);
  AIBinder* e = b->ext;
  AIBinder_incStrong(e);
  pthread_mutex_unlock(&g_lock);
  return e;
}

EXPORT binder_status_t AIBinder_getExtension(AIBinder* b, AIBinder** out) {
  if (b == NULL || out == NULL)
    return STATUS_UNEXPECTED_NULL;
  *out = NULL;
  if (b->local) {
    *out = local_extension(b);
    return STATUS_OK;
  }
  JNIEnv* env = env_of();
  AParcel *in = env != NULL ? obtain(env, b) : NULL, *reply = NULL;
  if (in == NULL)
    return STATUS_NO_MEMORY;
  binder_status_t st = transact(env, b, EXTENSION_TRANSACTION, in, &reply, 0);
  AParcel_delete(in);
  if (st == STATUS_OK)
    st = AParcel_readStrongBinder(reply, out);
  else if (st == STATUS_UNKNOWN_TRANSACTION)
    st = STATUS_OK;  // an object that has none to speak of
  AParcel_delete(reply);
  return st;
}

static jobject j_extension(JNIEnv* env, jclass k, jlong ptr) {
  (void)k;
  AIBinder* e = local_extension((AIBinder*)(intptr_t)ptr);
  jobject j = java_of(env, e);
  AIBinder_decStrong(e);
  return j;
}

// ---- Death
// -------------------------------------------------------------------------

EXPORT AIBinder_DeathRecipient* AIBinder_DeathRecipient_new(
    AIBinder_DeathRecipient_onBinderDied on_died) {
  AIBinder_DeathRecipient* r = on_died != NULL ? calloc(1, sizeof(*r)) : NULL;
  if (r != NULL)
    r->on_died = on_died;
  return r;
}

EXPORT void AIBinder_DeathRecipient_setOnUnlinked(
    AIBinder_DeathRecipient* r,
    AIBinder_DeathRecipient_onBinderUnlinked f) {
  r->on_unlinked = f;
}

// Takes the first link that matches out of the list: the id where it is not 0,
// else the recipient, and the target and cookie where a target is given.
static Link* take_link(JNIEnv* env,
                       jlong id,
                       const AIBinder_DeathRecipient* r,
                       jobject target,
                       const void* cookie) {
  pthread_mutex_lock(&g_lock);
  Link *l = NULL, **p = &g_links;
  for (; (l = *p) != NULL; p = &l->next) {
    if (id != 0 ? l->id == id
                : l->recipient == r &&
                      (target == NULL ||
                       (l->cookie == cookie &&
                        (*env)->IsSameObject(env, l->target, target)))) {
      *p = l->next;
      break;
    }
  }
  pthread_mutex_unlock(&g_lock);
  return l;
}

static void end_link(JNIEnv* env, Link* l, bool unlink) {
  if (unlink) {
    (*env)->CallStaticVoidMethod(env, J.native, J.unlink, l->target, l->death);
    threw(env);
  }
  if (l->on_unlinked != NULL)
    l->on_unlinked(l->cookie);
  (*env)->DeleteGlobalRef(env, l->target);
  (*env)->DeleteGlobalRef(env, l->death);
  free(l);
}

EXPORT void AIBinder_DeathRecipient_delete(AIBinder_DeathRecipient* r) {
  JNIEnv* env = r != NULL ? env_of() : NULL;
  for (Link* l; env != NULL && (l = take_link(env, 0, r, NULL, NULL)) != NULL;)
    end_link(env, l, true);
  free(r);
}

EXPORT binder_status_t AIBinder_linkToDeath(AIBinder* b,
                                            AIBinder_DeathRecipient* r,
                                            void* cookie) {
  if (b == NULL || r == NULL)
    return STATUS_UNEXPECTED_NULL;
  if (!AIBinder_isRemote(b))
    return STATUS_INVALID_OPERATION;
  JNIEnv* env = env_of();
  Link* l = env != NULL ? calloc(1, sizeof(*l)) : NULL;
  if (l == NULL)
    return STATUS_NO_MEMORY;
  l->recipient = r;
  l->on_died = r->on_died;
  l->on_unlinked = r->on_unlinked;
  l->cookie = cookie;
  l->target = (*env)->NewGlobalRef(env, b->target);
  pthread_mutex_lock(&g_lock);
  l->id = g_next_link++;
  pthread_mutex_unlock(&g_lock);
  jobject d =
      (*env)->CallStaticObjectMethod(env, J.native, J.link, l->target, l->id);
  if (threw(env) || d == NULL) {
    (*env)->DeleteGlobalRef(env, l->target);
    free(l);
    return STATUS_DEAD_OBJECT;
  }
  l->death = (*env)->NewGlobalRef(env, d);
  (*env)->DeleteLocalRef(env, d);
  const jlong id = l->id;
  pthread_mutex_lock(&g_lock);
  l->next = g_links;
  g_links = l;
  pthread_mutex_unlock(&g_lock);
  // Died in between: nDied found nothing to tell. Told now, as a death after
  // the link.
  if (!AIBinder_isAlive(b))
    j_died(env, NULL, id);
  return STATUS_OK;
}

EXPORT binder_status_t AIBinder_unlinkToDeath(AIBinder* b,
                                              AIBinder_DeathRecipient* r,
                                              void* cookie) {
  if (b == NULL || r == NULL)
    return STATUS_UNEXPECTED_NULL;
  JNIEnv* env = b->local ? NULL : env_of();
  Link* l = env != NULL ? take_link(env, 0, r, b->target, cookie) : NULL;
  if (l == NULL)
    return STATUS_NAME_NOT_FOUND;
  end_link(env, l, true);
  return STATUS_OK;
}

static void j_died(JNIEnv* env, jclass k, jlong id) {
  (void)k;
  Link* l = take_link(env, id, NULL, NULL, NULL);
  if (l == NULL)
    return;
  l->on_died(l->cookie);
  end_link(env, l, false);
}

// ---- AParcel
// -------------------------------------------------------------------------

// Opens a function on a parcel: its environment in `env`.
#define ON(p)                      \
  JNIEnv* env = env_of();          \
  if ((p) == NULL)                 \
    return STATUS_UNEXPECTED_NULL; \
  if (env == NULL)                 \
  return STATUS_NO_INIT

static binder_status_t written(JNIEnv* env) {
  return threw(env) ? STATUS_UNKNOWN_ERROR : STATUS_OK;
}

// Java's Parcel answers 0 for a number past the end; the NDK says so.
static binder_status_t has(JNIEnv* env, const AParcel* p, jint bytes) {
  const jint avail = (*env)->CallIntMethod(env, p->java, J.avail);
  return threw(env) || avail < bytes ? STATUS_NOT_ENOUGH_DATA : STATUS_OK;
}

EXPORT binder_status_t AParcel_setDataPosition(const AParcel* p, int32_t pos) {
  ON(p);
  if (pos < 0)
    return STATUS_BAD_VALUE;
  (*env)->CallVoidMethod(env, p->java, J.set_pos, pos);
  return written(env);
}
EXPORT int32_t AParcel_getDataPosition(const AParcel* p) {
  JNIEnv* env = env_of();
  const jint v = env != NULL ? (*env)->CallIntMethod(env, p->java, J.pos) : 0;
  return env == NULL || threw(env) ? 0 : v;
}
EXPORT int32_t AParcel_getDataSize(const AParcel* p) {
  JNIEnv* env = env_of();
  const jint v = env != NULL ? (*env)->CallIntMethod(env, p->java, J.size) : 0;
  return env == NULL || threw(env) ? 0 : v;
}
EXPORT binder_status_t AParcel_reset(AParcel* p) {
  ON(p);
  (*env)->CallVoidMethod(env, p->java, J.set_size, 0);
  return written(env);
}
EXPORT binder_status_t AParcel_appendFrom(const AParcel* from,
                                          AParcel* to,
                                          int32_t start,
                                          int32_t size) {
  ON(to);
  if (from == NULL)
    return STATUS_UNEXPECTED_NULL;
  if (start < 0 || size < 0 || start > AParcel_getDataSize(from) - size)
    return STATUS_BAD_VALUE;
  (*env)->CallVoidMethod(env, to->java, J.append, from->java, start, size);
  return written(env);
}

#define NUMBER(name, type, jtype, Call, r, w, bytes)                     \
  EXPORT binder_status_t AParcel_write##name(AParcel* p, type v) {       \
    ON(p);                                                               \
    (*env)->CallVoidMethod(env, p->java, J.w, (jtype)v);                 \
    return written(env);                                                 \
  }                                                                      \
  EXPORT binder_status_t AParcel_read##name(const AParcel* p, type* v) { \
    ON(p);                                                               \
    const binder_status_t st = has(env, p, bytes);                       \
    if (st != STATUS_OK)                                                 \
      return st;                                                         \
    *v = (type)(*env)->Call(env, p->java, J.r);                          \
    return written(env);                                                 \
  }
NUMBER(Int32, int32_t, jint, CallIntMethod, r_int, w_int, 4)
NUMBER(Uint32, uint32_t, jint, CallIntMethod, r_int, w_int, 4)
NUMBER(Int64, int64_t, jlong, CallLongMethod, r_long, w_long, 8)
NUMBER(Uint64, uint64_t, jlong, CallLongMethod, r_long, w_long, 8)
NUMBER(Float, float, jfloat, CallFloatMethod, r_float, w_float, 4)
NUMBER(Double, double, jdouble, CallDoubleMethod, r_double, w_double, 8)
NUMBER(Bool, bool, jint, CallIntMethod, r_int, w_int, 4)
NUMBER(Char, char16_t, jint, CallIntMethod, r_int, w_int, 4)
NUMBER(Byte, int8_t, jint, CallIntMethod, r_int, w_int, 4)

EXPORT binder_status_t AParcel_writeStrongBinder(AParcel* p, AIBinder* b) {
  ON(p);
  jobject j = java_of(env, b);
  if (b != NULL && j == NULL)
    return STATUS_NO_MEMORY;
  (*env)->CallVoidMethod(env, p->java, J.w_binder, j);
  (*env)->DeleteLocalRef(env, j);
  return written(env);
}
EXPORT binder_status_t AParcel_readStrongBinder(const AParcel* p,
                                                AIBinder** b) {
  ON(p);
  const binder_status_t st = has(env, p, 4);
  if (st != STATUS_OK)
    return st;
  jobject j = (*env)->CallObjectMethod(env, p->java, J.r_binder);
  if (threw(env))
    return STATUS_BAD_TYPE;
  *b = from_java(env, j);
  const bool lost = j != NULL && *b == NULL;
  (*env)->DeleteLocalRef(env, j);
  return lost ? STATUS_NO_MEMORY : STATUS_OK;
}

EXPORT binder_status_t AParcel_writeParcelFileDescriptor(AParcel* p, int fd) {
  if (fd < 0)
    return fd == -1 ? AParcel_writeInt32(p, 0) : STATUS_UNKNOWN_ERROR;
  ON(p);
  (*env)->CallStaticVoidMethod(env, J.native, J.write_fd, p->java, (jint)fd);
  return written(env);
}
EXPORT binder_status_t AParcel_readParcelFileDescriptor(const AParcel* p,
                                                        int* fd) {
  ON(p);
  const binder_status_t st = has(env, p, 4);
  if (st != STATUS_OK)
    return st;
  const jint v = (*env)->CallStaticIntMethod(env, J.native, J.read_fd, p->java);
  if (threw(env))
    return STATUS_BAD_TYPE;
  *fd = v;
  return STATUS_OK;
}

EXPORT binder_status_t AParcel_writeString(AParcel* p,
                                           const char* s,
                                           int32_t n) {
  ON(p);
  if (s == NULL ? n != -1 : n < 0)
    return STATUS_BAD_VALUE;
  jstring j = s != NULL ? to_java(env, s, (size_t)n) : NULL;
  if (s != NULL && j == NULL)
    return STATUS_NO_MEMORY;
  (*env)->CallVoidMethod(env, p->java, J.w_string, j);
  (*env)->DeleteLocalRef(env, j);
  return written(env);
}

// The next string in `*out`, a local reference: NULL for a null one.
static binder_status_t next_string(JNIEnv* env,
                                   const AParcel* p,
                                   jstring* out) {
  const jint at = AParcel_getDataPosition(p);
  int32_t n;
  binder_status_t st = AParcel_readInt32(p, &n);
  if (st != STATUS_OK)
    return st;
  *out = NULL;
  if (n == -1)
    return STATUS_OK;
  if (n < -1)
    return STATUS_UNEXPECTED_NULL;
  if (n > INT32_MAX / 2 - 2 || (st = has(env, p, 2 * (n + 1))) != STATUS_OK)
    return STATUS_UNEXPECTED_NULL;
  (*env)->CallVoidMethod(env, p->java, J.set_pos, at);
  *out = (*env)->CallObjectMethod(env, p->java, J.r_string);
  return threw(env) || *out == NULL ? STATUS_UNEXPECTED_NULL : STATUS_OK;
}

EXPORT binder_status_t AParcel_readString(const AParcel* p,
                                          void* data,
                                          AParcel_stringAllocator allocate) {
  ON(p);
  jstring j;
  binder_status_t st = next_string(env, p, &j);
  if (st != STATUS_OK)
    return st;
  if (j == NULL)
    return allocate(data, -1, NULL) ? STATUS_OK : STATUS_UNEXPECTED_NULL;
  st = give_string(env, j, data, allocate);
  (*env)->DeleteLocalRef(env, j);
  return st;
}

// ---- Arrays: a length, -1 for a null one, then the elements.

static binder_status_t write_length(AParcel* p, bool null, int32_t n) {
  if (n < -1 || (null ? n > 0 : n < 0))
    return STATUS_BAD_VALUE;
  return AParcel_writeInt32(p, n);
}

// `bytes`: the least an element takes, so a length the parcel cannot hold is
// refused before anything is allocated for it.
static binder_status_t read_length(JNIEnv* env,
                                   const AParcel* p,
                                   int32_t* n,
                                   int bytes) {
  const binder_status_t st = AParcel_readInt32(p, n);
  if (st != STATUS_OK)
    return st;
  if (*n < -1)
    return STATUS_BAD_VALUE;
  if (*n <= 0)
    return STATUS_OK;
  return *n > INT32_MAX / bytes || has(env, p, *n * bytes) != STATUS_OK
             ? STATUS_NO_MEMORY
             : STATUS_OK;
}

// Numbers kept side by side, moved in one piece as Java's byte, int or long
// array: the bytes in the parcel are the same.
#define NUMBERS(Name, type, jarr, jtype, New, Set, Get, w, c)                  \
  EXPORT binder_status_t AParcel_write##Name##Array(AParcel* p, const type* a, \
                                                    int32_t n) {               \
    ON(p);                                                                     \
    if (a == NULL || n <= 0)                                                   \
      return write_length(p, a == NULL, n);                                    \
    jarr j = (*env)->New(env, n);                                              \
    if (j == NULL)                                                             \
      return threw(env), STATUS_NO_MEMORY;                                     \
    (*env)->Set(env, j, 0, n, (const jtype*)a);                                \
    (*env)->CallVoidMethod(env, p->java, J.w, j);                              \
    (*env)->DeleteLocalRef(env, j);                                            \
    return written(env);                                                       \
  }                                                                            \
  EXPORT binder_status_t AParcel_read##Name##Array(                            \
      const AParcel* p, void* data,                                            \
      bool (*allocate)(void*, int32_t, type**)) {                              \
    ON(p);                                                                     \
    const jint at = AParcel_getDataPosition(p);                                \
    int32_t n;                                                                 \
    const binder_status_t st = read_length(env, p, &n, sizeof(type));          \
    if (st != STATUS_OK)                                                       \
      return st;                                                               \
    type* out = NULL;                                                          \
    if (!allocate(data, n, &out))                                              \
      return STATUS_NO_MEMORY;                                                 \
    if (n <= 0)                                                                \
      return STATUS_OK;                                                        \
    if (out == NULL)                                                           \
      return STATUS_NO_MEMORY;                                                 \
    (*env)->CallVoidMethod(env, p->java, J.set_pos, at);                       \
    jarr j = (*env)->CallObjectMethod(env, p->java, J.c);                      \
    if (threw(env) || j == NULL)                                               \
      return STATUS_NO_MEMORY;                                                 \
    (*env)->Get(env, j, 0, n, (jtype*)out);                                    \
    (*env)->DeleteLocalRef(env, j);                                            \
    return written(env);                                                       \
  }
#define INTS                                                                  \
  jintArray, jint, NewIntArray, SetIntArrayRegion, GetIntArrayRegion, w_ints, \
      c_ints
#define LONGS                                                              \
  jlongArray, jlong, NewLongArray, SetLongArrayRegion, GetLongArrayRegion, \
      w_longs, c_longs
#define BYTES                                                              \
  jbyteArray, jbyte, NewByteArray, SetByteArrayRegion, GetByteArrayRegion, \
      w_bytes, c_bytes
#define NUMBERS_(...) NUMBERS(__VA_ARGS__)
NUMBERS_(Int32, int32_t, INTS)
NUMBERS_(Uint32, uint32_t, INTS)
NUMBERS_(Float, float, INTS)
NUMBERS_(Int64, int64_t, LONGS)
NUMBERS_(Uint64, uint64_t, LONGS)
NUMBERS_(Double, double, LONGS)
NUMBERS_(Byte, int8_t, BYTES)

// Each char is an int in a parcel.
EXPORT binder_status_t AParcel_writeCharArray(AParcel* p,
                                              const char16_t* a,
                                              int32_t n) {
  binder_status_t st = write_length(p, a == NULL, n);
  for (int32_t i = 0; st == STATUS_OK && i < n; i++)
    st = AParcel_writeChar(p, a[i]);
  return st;
}
EXPORT binder_status_t
AParcel_readCharArray(const AParcel* p,
                      void* data,
                      AParcel_charArrayAllocator allocate) {
  ON(p);
  int32_t n;
  binder_status_t st = read_length(env, p, &n, 4);
  char16_t* out = NULL;
  if (st != STATUS_OK)
    return st;
  if (!allocate(data, n, &out) || (n > 0 && out == NULL))
    return STATUS_NO_MEMORY;
  for (int32_t i = 0; st == STATUS_OK && i < n; i++)
    st = AParcel_readChar(p, &out[i]);
  return st;
}

EXPORT binder_status_t AParcel_writeBoolArray(AParcel* p,
                                              const void* a,
                                              int32_t n,
                                              AParcel_boolArrayGetter get) {
  binder_status_t st = write_length(p, n < 0, n);
  for (int32_t i = 0; st == STATUS_OK && i < n; i++)
    st = AParcel_writeBool(p, get(a, (size_t)i));
  return st;
}
EXPORT binder_status_t
AParcel_readBoolArray(const AParcel* p,
                      void* a,
                      AParcel_boolArrayAllocator allocate,
                      AParcel_boolArraySetter set) {
  ON(p);
  int32_t n;
  binder_status_t st = read_length(env, p, &n, 4);
  if (st == STATUS_OK && !allocate(a, n))
    st = STATUS_NO_MEMORY;
  for (int32_t i = 0; st == STATUS_OK && i < n; i++) {
    bool v;
    if ((st = AParcel_readBool(p, &v)) == STATUS_OK)
      set(a, (size_t)i, v);
  }
  return st;
}

EXPORT binder_status_t
AParcel_writeStringArray(AParcel* p,
                         const void* a,
                         int32_t n,
                         AParcel_stringArrayElementGetter get) {
  binder_status_t st = write_length(p, n < 0, n);
  for (int32_t i = 0; st == STATUS_OK && i < n; i++) {
    int32_t len = 0;
    const char* s = get(a, (size_t)i, &len);
    st = AParcel_writeString(p, s, len);
  }
  return st;
}

typedef struct {
  void* array;
  size_t index;
  AParcel_stringArrayElementAllocator allocate;
} Element;
static bool alloc_element(void* data, int32_t n, char** out) {
  Element* e = data;
  return e->allocate(e->array, e->index, n, out);
}
EXPORT binder_status_t
AParcel_readStringArray(const AParcel* p,
                        void* a,
                        AParcel_stringArrayAllocator allocate,
                        AParcel_stringArrayElementAllocator element) {
  ON(p);
  int32_t n;
  binder_status_t st = read_length(env, p, &n, 4);
  if (st == STATUS_OK && !allocate(a, n))
    st = STATUS_NO_MEMORY;
  for (int32_t i = 0; st == STATUS_OK && i < n; i++) {
    Element e = {a, (size_t)i, element};
    st = AParcel_readString(p, &e, alloc_element);
  }
  return st;
}

EXPORT binder_status_t
AParcel_writeParcelableArray(AParcel* p,
                             const void* a,
                             int32_t n,
                             AParcel_writeParcelableElement write) {
  binder_status_t st = write_length(p, n < 0, n);
  for (int32_t i = 0; st == STATUS_OK && i < n; i++)
    st = write(p, a, (size_t)i);
  return st;
}
EXPORT binder_status_t
AParcel_readParcelableArray(const AParcel* p,
                            void* a,
                            AParcel_parcelableArrayAllocator allocate,
                            AParcel_readParcelableElement read) {
  ON(p);
  int32_t n;
  binder_status_t st = read_length(env, p, &n, 1);
  if (st == STATUS_OK && !allocate(a, n))
    st = STATUS_NO_MEMORY;
  for (int32_t i = 0; st == STATUS_OK && i < n; i++)
    st = read(p, a, (size_t)i);
  return st;
}

EXPORT binder_status_t AParcel_marshal(const AParcel* p,
                                       uint8_t* out,
                                       size_t start,
                                       size_t len) {
  ON(p);
  jbyteArray j = (*env)->CallObjectMethod(env, p->java, J.marshal);
  if (threw(env) || j == NULL)  // it holds binders or descriptors
    return STATUS_INVALID_OPERATION;
  const size_t n = (size_t)(*env)->GetArrayLength(env, j);
  const bool fits = start <= n && len <= n - start;
  if (fits)
    (*env)->GetByteArrayRegion(env, j, (jsize)start, (jsize)len, (jbyte*)out);
  (*env)->DeleteLocalRef(env, j);
  return fits ? written(env) : STATUS_BAD_VALUE;
}
EXPORT binder_status_t AParcel_unmarshal(AParcel* p,
                                         const uint8_t* in,
                                         size_t len) {
  ON(p);
  if (len > INT32_MAX)
    return STATUS_BAD_VALUE;
  jbyteArray j = (*env)->NewByteArray(env, (jsize)len);
  if (j == NULL)
    return threw(env), STATUS_NO_MEMORY;
  (*env)->SetByteArrayRegion(env, j, 0, (jsize)len, (const jbyte*)in);
  (*env)->CallVoidMethod(env, p->java, J.unmarshal, j, 0, (jint)len);
  (*env)->DeleteLocalRef(env, j);
  return written(env);
}

// ---- AStatus
// ---------------------------------------------------------------------------

static AStatus g_ok;

static AStatus* new_status(binder_exception_t e,
                           int32_t code,
                           const char* message) {
  if (e > EX_NONE || (e < EX_PARCELABLE && e != EX_TRANSACTION_FAILED))
    e = EX_TRANSACTION_FAILED;
  if (e == EX_TRANSACTION_FAILED && code == 0)
    code = STATUS_FAILED_TRANSACTION;
  AStatus* s = calloc(1, sizeof(*s));
  if (s == NULL)
    abort();  // the API cannot say so, and a NULL would read as a crash
              // elsewhere
  s->exception = e;
  s->code = code;
  s->message = copy_string(message);
  return s;
}

EXPORT AStatus* AStatus_newOk(void) {
  return &g_ok;
}
EXPORT AStatus* AStatus_fromExceptionCode(binder_exception_t e) {
  return new_status(e, 0, NULL);
}
EXPORT AStatus* AStatus_fromExceptionCodeWithMessage(binder_exception_t e,
                                                     const char* m) {
  return new_status(e, 0, m);
}
EXPORT AStatus* AStatus_fromServiceSpecificError(int32_t code) {
  return new_status(EX_SERVICE_SPECIFIC, code, NULL);
}
EXPORT AStatus* AStatus_fromServiceSpecificErrorWithMessage(int32_t code,
                                                            const char* m) {
  return new_status(EX_SERVICE_SPECIFIC, code, m);
}
EXPORT AStatus* AStatus_fromStatus(binder_status_t st) {
  return st == STATUS_OK ? new_status(EX_NONE, 0, NULL)
                         : new_status(EX_TRANSACTION_FAILED, st, NULL);
}
EXPORT bool AStatus_isOk(const AStatus* s) {
  return s->exception == EX_NONE;
}
EXPORT binder_exception_t AStatus_getExceptionCode(const AStatus* s) {
  return s->exception;
}
EXPORT int32_t AStatus_getServiceSpecificError(const AStatus* s) {
  return s->exception == EX_SERVICE_SPECIFIC ? s->code : 0;
}
EXPORT binder_status_t AStatus_getStatus(const AStatus* s) {
  return s->exception == EX_TRANSACTION_FAILED ? s->code : STATUS_OK;
}
EXPORT const char* AStatus_getMessage(const AStatus* s) {
  return s->message != NULL ? s->message : "";
}
EXPORT const char* AStatus_getDescription(const AStatus* s) {
  char* out = NULL;
  if (s->exception == EX_NONE)
    out = strdup("Status(-0, EX_NONE): ''");
  else if (asprintf(&out, "Status(%d, %d): '%s'", s->exception, s->code,
                    AStatus_getMessage(s)) < 0)
    out = NULL;
  return out != NULL ? out : strdup("");
}
EXPORT void AStatus_deleteDescription(const char* d) {
  free((void*)d);
}
EXPORT void AStatus_delete(AStatus* s) {
  if (s == NULL || s == &g_ok)
    return;
  free(s->message);
  free(s);
}

EXPORT binder_status_t AParcel_writeStatusHeader(AParcel* p, const AStatus* s) {
  if (s == NULL)
    return STATUS_UNEXPECTED_NULL;
  if (s->exception == EX_TRANSACTION_FAILED)
    return s->code;
  binder_status_t st = AParcel_writeInt32(p, s->exception);
  if (st != STATUS_OK || s->exception == EX_NONE)
    return st;
  const char* m = AStatus_getMessage(s);
  if ((st = AParcel_writeString(p, m, (int32_t)strlen(m))) != STATUS_OK ||
      (st = AParcel_writeInt32(p, 0)) != STATUS_OK)  // no stack trace
    return st;
  if (s->exception == EX_SERVICE_SPECIFIC)
    return AParcel_writeInt32(p, s->code);
  return s->exception == EX_PARCELABLE ? AParcel_writeInt32(p, 0) : STATUS_OK;
}

// Past a part that starts with its own size, the size included.
static binder_status_t skip_part(const AParcel* p) {
  const int32_t at = AParcel_getDataPosition(p);
  int32_t size;
  const binder_status_t st = AParcel_readInt32(p, &size);
  if (st != STATUS_OK)
    return st;
  if (size < 0 || size > AParcel_getDataSize(p) - at)
    return STATUS_UNKNOWN_ERROR;
  return size > 4 ? AParcel_setDataPosition(p, at + size) : STATUS_OK;
}

EXPORT binder_status_t AParcel_readStatusHeader(const AParcel* p,
                                                AStatus** out) {
  ON(p);
  int32_t e, code = 0;
  binder_status_t st = AParcel_readInt32(p, &e);
  if (st == STATUS_OK &&
      e == -127) {  // noted app-ops come before the exception
    if ((st = skip_part(p)) == STATUS_OK)
      st = AParcel_readInt32(p, &e);
  }
  if (st == STATUS_OK &&
      e == -128) {  // a reply header (StrictMode's) means none was thrown
    st = skip_part(p);
    e = EX_NONE;
  }
  if (st != STATUS_OK)
    return st;
  if (e == EX_NONE) {
    *out = new_status(EX_NONE, 0, NULL);
    return STATUS_OK;
  }
  jstring j;
  if ((st = next_string(env, p, &j)) != STATUS_OK)
    return st;
  char* m = NULL;
  if (j != NULL)
    st = give_string(env, j, &m, alloc_plain);
  (*env)->DeleteLocalRef(env, j);
  if (st == STATUS_OK)
    st = skip_part(p);  // the stack trace
  if (st == STATUS_OK && e == EX_SERVICE_SPECIFIC)
    st = AParcel_readInt32(p, &code);
  else if (st == STATUS_OK && e == EX_PARCELABLE)
    st = skip_part(p);
  if (st == STATUS_OK)
    *out = new_status(e, code, m);
  free(m);
  return st;
}
