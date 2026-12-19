// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture (#570); NDK Binder headers (AOSP,
// Apache-2.0). No GPL-3.0 sources.
//
// The native half of the ndk-binder fixture: an object of a class of its own,
// and a caller of one that Java made. Each check that fails is named in a log
// line.
#include <uchar.h>

#include <android/binder_ibinder.h>
#include <android/binder_ibinder_jni.h>
#include <android/binder_parcel.h>
#include <android/binder_parcel_jni.h>
#include <android/log.h>
#include <jni.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "acl", __VA_ARGS__)
#define CHECK(c) \
  ((c) ? (void)0 : (void)(bad++, LOG("NB: BAD line %d: %s", __LINE__, #c)))

static int bad, created, destroyed;
static AIBinder_Class *g_class, *g_other;
static AIBinder* g_mine;
static jint g_uid;  // the app's, as Java has it

static void* on_create(void* args) {
  created++;
  return args;
}
static void on_destroy(void* user) {
  (void)user;
  __atomic_fetch_add(&destroyed, 1, __ATOMIC_SEQ_CST);
}

static bool alloc_string(void* data, int32_t n, char** out) {
  if (n < 0)
    return true;
  *(char**)data = *out = malloc((size_t)n);
  return true;
}
typedef struct {
  int32_t n;
  int64_t* v;
} Longs;
static bool alloc_longs(void* data, int32_t n, int64_t** out) {
  Longs* l = data;
  l->n = n;
  l->v = *out = n > 0 ? malloc((size_t)n * 8) : NULL;
  return true;
}

// 1: (int a, String s, IBinder b, ParcelFileDescriptor fd, long[] v) ->
//    status, a + the sum of v, s, b, the first byte of fd. 2: answers
//    STATUS_BAD_VALUE.
// 3: a service specific error. 4: gives the same object back.
static binder_status_t on_transact(AIBinder* b,
                                   transaction_code_t code,
                                   const AParcel* in,
                                   AParcel* out) {
  CHECK(AIBinder_getUserData(b) == &bad);
  CHECK(AIBinder_isHandlingTransaction());
  CHECK((jint)AIBinder_getCallingUid() == g_uid);
  if (code == 1) {
    int32_t a = 0;
    char* s = NULL;
    AIBinder* o = NULL;
    int fd = -1;
    Longs v = {0, NULL};
    CHECK(AParcel_readInt32(in, &a) == STATUS_OK);
    CHECK(AParcel_readString(in, &s, alloc_string) == STATUS_OK);
    CHECK(AParcel_readStrongBinder(in, &o) == STATUS_OK);
    CHECK(AParcel_readParcelFileDescriptor(in, &fd) == STATUS_OK);
    CHECK(AParcel_readInt64Array(in, &v, alloc_longs) == STATUS_OK);
    int32_t past;
    CHECK(AParcel_readInt32(in, &past) == STATUS_NOT_ENOUGH_DATA);
    int64_t sum = a;
    for (int32_t i = 0; i < v.n; i++)
      sum += v.v[i];
    int8_t c = 0;
    CHECK(read(fd, &c, 1) == 1);
    close(fd);
    AStatus* ok = AStatus_newOk();
    CHECK(AParcel_writeStatusHeader(out, ok) == STATUS_OK);
    AParcel_writeInt64(out, sum);
    AParcel_writeString(out, s, (int32_t)strlen(s));
    AParcel_writeStrongBinder(out, o);
    AParcel_writeByte(out, c);
    AIBinder_decStrong(o);
    free(s);
    free(v.v);
    return STATUS_OK;
  }
  if (code == 2)
    return STATUS_BAD_VALUE;
  if (code == 3) {
    AStatus* st = AStatus_fromServiceSpecificErrorWithMessage(
        42, "no gr\xc3\xbc\xc3\x9f");
    const binder_status_t r = AParcel_writeStatusHeader(out, st);
    AStatus_delete(st);
    return r;
  }
  if (code == 4) {
    AIBinder* o = NULL;
    AParcel_readStrongBinder(in, &o);
    CHECK(o == b);
    AParcel_writeStrongBinder(out, o);
    AIBinder_decStrong(o);
    return STATUS_OK;
  }
  if (code == 5) {  // calls back the object it is given, in the middle of this
    AIBinder* o = NULL;
    AParcel *ask = NULL, *said = NULL;
    AStatus* st = NULL;
    CHECK(AParcel_readStrongBinder(in, &o) == STATUS_OK);
    CHECK(AIBinder_isRemote(o) && AIBinder_associateClass(o, g_class));
    CHECK(AIBinder_prepareTransaction(o, &ask) == STATUS_OK);
    CHECK(AIBinder_transact(o, 3, &ask, &said, 0) == STATUS_OK);
    CHECK(AParcel_readStatusHeader(said, &st) == STATUS_OK);
    const binder_status_t r = AParcel_writeStatusHeader(out, st);
    AParcel_writeInt32(out, bad);
    AStatus_delete(st);
    AParcel_delete(said);
    AIBinder_decStrong(o);
    return r;
  }
  if (code == 6)
    _exit(0);
  return STATUS_UNKNOWN_TRANSACTION;
}

JNIEXPORT jobject JNICALL Java_com_acl_ndkbinder_Main_make(JNIEnv* env,
                                                           jclass c,
                                                           jint uid) {
  (void)c;
  g_uid = uid;
  g_class = AIBinder_Class_define("com.acl.INative", on_create, on_destroy,
                                  on_transact);
  g_other = AIBinder_Class_define("com.acl.IJava", on_create, on_destroy,
                                  on_transact);
  CHECK(g_class != NULL && g_other != NULL);
  g_mine = AIBinder_new(g_class, &bad);
  CHECK(created == 1 && !AIBinder_isRemote(g_mine) && AIBinder_isAlive(g_mine));
  CHECK(AIBinder_getClass(g_mine) == g_class &&
        !AIBinder_associateClass(g_mine, g_other));
  jobject j = AIBinder_toJavaBinder(env, g_mine);
  jobject again = AIBinder_toJavaBinder(env, g_mine);
  CHECK(j != NULL && (*env)->IsSameObject(env, j, again));
  AIBinder* back = AIBinder_fromJavaBinder(env, j);
  CHECK(back == g_mine);
  AIBinder_decStrong(back);
  return j;
}

// Calls the Java object: 7 (int, String) -> no exception, String; 8 throws
// IllegalStateException("not now"); 9 answers false. From a thread Java does
// not know.
static void* call_java(void* arg) {
  AIBinder* b = arg;
  AParcel *in = NULL, *out = NULL;
  AStatus* st = NULL;
  CHECK(AIBinder_prepareTransaction(b, &in) ==
        STATUS_INVALID_OPERATION);  // no class yet
  CHECK(!AIBinder_associateClass(b, g_class));
  CHECK(AIBinder_associateClass(b, g_other));
  CHECK(AIBinder_ping(b) == STATUS_OK && !AIBinder_isRemote(b));

  CHECK(AIBinder_prepareTransaction(b, &in) == STATUS_OK);
  AParcel_writeInt32(in, 5);
  AParcel_writeString(in, "a\xf0\x9f\x98\x80z\xff",
                      7);  // a, U+1F600, z, not UTF-8
  CHECK(AIBinder_transact(b, 7, &in, &out, 0) == STATUS_OK && in == NULL);
  CHECK(AParcel_readStatusHeader(out, &st) == STATUS_OK && AStatus_isOk(st));
  AStatus_delete(st);
  char* s = NULL;
  CHECK(AParcel_readString(out, &s, alloc_string) == STATUS_OK);
  CHECK(s != NULL && strcmp(s, "5:a\xf0\x9f\x98\x80z\xef\xbf\xbd:5") == 0);
  free(s);
  s = NULL;
  CHECK(AParcel_readString(out, &s, alloc_string) == STATUS_OK &&
        s == NULL);  // null
  AParcel_delete(out);

  CHECK(AIBinder_prepareTransaction(b, &in) == STATUS_OK);
  CHECK(AIBinder_transact(b, 8, &in, &out, 0) == STATUS_OK);
  CHECK(AParcel_readStatusHeader(out, &st) == STATUS_OK);
  CHECK(AStatus_getExceptionCode(st) == EX_ILLEGAL_STATE);
  CHECK(strcmp(AStatus_getMessage(st), "not now") == 0);
  AStatus_delete(st);
  int32_t after = 0;
  CHECK(AParcel_readInt32(out, &after) == STATUS_OK &&
        after == 77);  // past its stack trace
  AParcel_delete(out);

  CHECK(AIBinder_prepareTransaction(b, &in) == STATUS_OK);
  CHECK(AIBinder_transact(b, 9, &in, &out, 0) == STATUS_UNKNOWN_TRANSACTION &&
        out == NULL);

  // A native object through the same door: its answer comes back as it was
  // given.
  CHECK(AIBinder_prepareTransaction(g_mine, &in) == STATUS_OK);
  CHECK(AIBinder_transact(g_mine, 2, &in, &out, 0) == STATUS_BAD_VALUE &&
        out == NULL);
  CHECK(AIBinder_prepareTransaction(g_mine, &in) == STATUS_OK);
  CHECK(AIBinder_transact(b, 7, &in, &out, 0) ==
        STATUS_BAD_VALUE);  // another's parcel
  CHECK(in == NULL);

  // A length the parcel cannot hold is refused, not allocated.
  AParcel* p = AParcel_create();
  AParcel_writeInt32(p, 1 << 28);
  AParcel_setDataPosition(p, 0);
  Longs v = {-5, NULL};
  CHECK(AParcel_readInt64Array(p, &v, alloc_longs) == STATUS_NO_MEMORY &&
        v.n == -5);
  AParcel_delete(p);
  return NULL;
}

JNIEXPORT jint JNICALL Java_com_acl_ndkbinder_Main_call(JNIEnv* env,
                                                        jclass c,
                                                        jobject j) {
  (void)c;
  AIBinder* b = AIBinder_fromJavaBinder(env, j);
  AIBinder* b2 = AIBinder_fromJavaBinder(env, j);
  CHECK(b != NULL && b == b2);
  AIBinder_decStrong(b2);
  pthread_t t;
  CHECK(pthread_create(&t, NULL, call_java, b) == 0);
  pthread_join(t, NULL);
  AIBinder_Weak* w = AIBinder_Weak_new(b);
  AIBinder* p = AIBinder_Weak_promote(w);
  CHECK(p == b);
  AIBinder_decStrong(p);
  AIBinder_decStrong(b);
  CHECK(AIBinder_Weak_promote(w) == NULL);
  AIBinder_Weak_delete(w);
  return bad;
}

// An object only Java holds. It is in no Parcel: a4l keeps any that has been in
// one.
JNIEXPORT jobject JNICALL Java_com_acl_ndkbinder_Main_gift(JNIEnv* env,
                                                           jclass c) {
  (void)c;
  AIBinder* b = AIBinder_new(g_class, &bad);
  jobject j = AIBinder_toJavaBinder(env, b);
  AIBinder_decStrong(b);
  CHECK(destroyed == 0);
  AIBinder_decStrong(
      AIBinder_new(g_class, &bad));  // one Java never saw goes at once
  CHECK(destroyed == 1);
  return j;
}
JNIEXPORT jint JNICALL Java_com_acl_ndkbinder_Main_destroyed(JNIEnv* env,
                                                             jclass c) {
  (void)env;
  (void)c;
  return __atomic_load_n(&destroyed, __ATOMIC_SEQ_CST);
}

// ---- An object in another process, whose class is the same code there.
static int died, unlinked;
static void on_died(void* cookie) {
  if (cookie == &died)
    __atomic_fetch_add(&died, 1, __ATOMIC_SEQ_CST);
}
static void on_unlinked(void* cookie) {
  (void)cookie;
  __atomic_fetch_add(&unlinked, 1, __ATOMIC_SEQ_CST);
}

static void* call_remote(void* arg) {
  AIBinder* b = arg;
  AParcel *in = NULL, *out = NULL;
  AStatus* st = NULL;
  CHECK(AIBinder_isRemote(b) && AIBinder_isAlive(b));
  CHECK(AIBinder_getUserData(b) == NULL);
  CHECK(!AIBinder_associateClass(b, g_other));
  CHECK(AIBinder_associateClass(b, g_class));
  CHECK(AIBinder_ping(b) == STATUS_OK);

  AIBinder* mine = AIBinder_new(g_class, &bad);
  int ends[2];
  CHECK(pipe(ends) == 0 && write(ends[1], "c", 1) == 1);
  const int64_t v[] = {1ll << 40, 2};
  CHECK(AIBinder_prepareTransaction(b, &in) == STATUS_OK);
  AParcel_writeInt32(in, 1);
  AParcel_writeString(in, "\xc3\xa5\xf0\x9f\x98\x80", 6);
  AParcel_writeStrongBinder(in, mine);
  AParcel_writeParcelFileDescriptor(in, ends[0]);
  AParcel_writeInt64Array(in, v, 2);
  CHECK(AIBinder_transact(b, 1, &in, &out, 0) == STATUS_OK);
  CHECK(AParcel_readStatusHeader(out, &st) == STATUS_OK && AStatus_isOk(st));
  AStatus_delete(st);
  int64_t sum = 0;
  char* s = NULL;
  AIBinder* back = NULL;
  int8_t c = 0;
  CHECK(AParcel_readInt64(out, &sum) == STATUS_OK && sum == (1ll << 40) + 3);
  CHECK(AParcel_readString(out, &s, alloc_string) == STATUS_OK);
  CHECK(s != NULL && strcmp(s, "\xc3\xa5\xf0\x9f\x98\x80") == 0);
  CHECK(AParcel_readStrongBinder(out, &back) == STATUS_OK && back == mine);
  CHECK(AParcel_readByte(out, &c) == STATUS_OK && c == 'c');
  free(s);
  AIBinder_decStrong(back);
  AParcel_delete(out);
  close(ends[0]);
  close(ends[1]);

  CHECK(AIBinder_prepareTransaction(b, &in) == STATUS_OK);
  AParcel_writeStrongBinder(in, mine);
  CHECK(AIBinder_transact(b, 5, &in, &out, 0) == STATUS_OK);
  CHECK(AParcel_readStatusHeader(out, &st) == STATUS_OK);
  CHECK(AStatus_getServiceSpecificError(st) == 42);
  CHECK(strcmp(AStatus_getMessage(st), "no gr\xc3\xbc\xc3\x9f") == 0);
  int32_t there = -1;
  CHECK(AParcel_readInt32(out, &there) == STATUS_OK &&
        there == 0);  // its checks
  AStatus_delete(st);
  AParcel_delete(out);

  CHECK(AIBinder_prepareTransaction(b, &in) == STATUS_OK);
  CHECK(AIBinder_transact(b, 2, &in, &out, 0) != STATUS_OK && out == NULL);
  CHECK(AIBinder_prepareTransaction(b, &in) == STATUS_OK);
  CHECK(AIBinder_transact(b, 99, &in, &out, 0) == STATUS_UNKNOWN_TRANSACTION);

  AIBinder_DeathRecipient* d = AIBinder_DeathRecipient_new(on_died);
  AIBinder_DeathRecipient_setOnUnlinked(d, on_unlinked);
  CHECK(AIBinder_linkToDeath(mine, d, NULL) == STATUS_INVALID_OPERATION);
  CHECK(AIBinder_linkToDeath(b, d, &died) == STATUS_OK);
  CHECK(AIBinder_linkToDeath(b, d, &bad) == STATUS_OK);
  CHECK(AIBinder_unlinkToDeath(b, d, &bad) == STATUS_OK && unlinked == 1);
  CHECK(AIBinder_unlinkToDeath(b, d, &bad) == STATUS_NAME_NOT_FOUND);
  CHECK(AIBinder_prepareTransaction(b, &in) == STATUS_OK);
  CHECK(AIBinder_transact(b, 6, &in, &out, FLAG_ONEWAY) == STATUS_OK);
  AParcel_delete(out);
  for (int i = 0; i < 100 && __atomic_load_n(&unlinked, __ATOMIC_SEQ_CST) < 2;
       i++)
    usleep(50000);
  CHECK(__atomic_load_n(&died, __ATOMIC_SEQ_CST) == 1);
  CHECK(__atomic_load_n(&unlinked, __ATOMIC_SEQ_CST) == 2);
  CHECK(!AIBinder_isAlive(b));
  CHECK(AIBinder_prepareTransaction(b, &in) == STATUS_OK);
  CHECK(AIBinder_transact(b, 1, &in, &out, 0) == STATUS_DEAD_OBJECT);
  AIBinder_DeathRecipient_delete(d);
  AIBinder_decStrong(mine);
  return NULL;
}

JNIEXPORT jint JNICALL Java_com_acl_ndkbinder_Main_remote(JNIEnv* env,
                                                          jclass c,
                                                          jobject j) {
  (void)c;
  AIBinder* b = AIBinder_fromJavaBinder(env, j);
  pthread_t t;
  CHECK(b != NULL);
  CHECK(pthread_create(&t, NULL, call_remote, b) == 0);
  pthread_join(t, NULL);
  AIBinder_decStrong(b);
  return bad;
}
