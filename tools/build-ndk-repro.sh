#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l tooling. Uses AOSP prebuilt clang + built bionic intermediates from a
# local AOSP checkout (paths overridable via env). Grounds docs/ndk-scope.md. No GPL-3.0 sources.
#
# Builds a real x86_64-linux-android (bionic-ABI) NDK-style .so and proves the host two-libc gap:
# a glibc process cannot dlopen it (glibc ld.so can't satisfy the bionic NEEDED libc.so/liblog.so).
# This is the negative control for docs/ndk-scope.md Stage 0b: it's why the bionic linker must be
# bootstrapped in-process (ADR-5 / R-6), not called via glibc dlopen.
#
# Usage: tools/build-ndk-repro.sh [out_dir]
#   ACL_AOSP_ROOT=/path/to/aosp   AOSP checkout root (required)
#   out_dir              where to place libndktest.so + dltest (default: mktemp)
set -euo pipefail

AOSP="${ACL_AOSP_ROOT:-}"
[ -n "$AOSP" ] || { echo "$(basename "$0"): set ACL_AOSP_ROOT to a built AOSP tree" >&2; exit 1; }
OUT="${1:-$(mktemp -d /tmp/ndk-repro.XXXXXX)}"
mkdir -p "$OUT"

CLANG="$AOSP/prebuilts/clang/host/linux-x86/clang-r450784d/bin/clang"
INT="$AOSP/out/soong/.intermediates"
# ACL_BIONIC_ARCH=arm64: the same library for arm64, against the tree's linux_bionic_arm64
# outputs, as tools/stage-bionic-runtime.sh stages them.
if [ "${ACL_BIONIC_ARCH:-x86_64}" = "arm64" ]; then
  V=linux_bionic_arm64
  # The machine's own C headers are for another architecture, so bionic's.
  TRIPLE=(aarch64-linux-android31 -nostdlibinc -I"$AOSP/bionic/libc/include"
          -I"$AOSP/bionic/libc/kernel/uapi" -I"$AOSP/bionic/libc/kernel/uapi/asm-arm64"
          -I"$AOSP/bionic/libc/kernel/android/uapi")
else
  V=android_x86_64
  TRIPLE=(x86_64-linux-android31)
fi
BIONIC_LIBC="$INT/bionic/libc/libc/${V}_shared/libc.so"
BIONIC_LIBLOG="$INT/system/logging/liblog/liblog/${V}_shared/liblog.so"
BIONIC_LIBDL="$INT/bionic/libdl/libdl/${V}_shared/libdl.so"
CRTBEGIN="$INT/bionic/libc/crtbegin_so/$V/crtbegin_so.o"
CRTEND="$INT/bionic/libc/crtend_so/$V/obj/bionic/libc/arch-common/bionic/crtend_so.o"
# Headers: the prebuilt NDK sysroot is often absent in an AOSP checkout; use the in-tree sources.
INC_JNI="$AOSP/libnativehelper/include_jni"           # jni.h
INC_LOG="$AOSP/system/logging/liblog/include"          # android/log.h
INC_SLES="$AOSP/frameworks/wilhelm/include"            # SLES/OpenSLES.h

for f in "$CLANG" "$BIONIC_LIBC" "$BIONIC_LIBLOG" "$BIONIC_LIBDL" "$CRTBEGIN" "$CRTEND"; do
  [ -e "$f" ] || { echo "MISSING: $f  (build bionic in \$AOSP, or set AOSP=)" >&2; exit 1; }
done

# a4l's libandroid.so, if a bionic runtime has been staged ($ACL_BIONIC_SYSROOT, or the sibling
# stage a caller just built). Linking it makes the repro exercise the NDK API exactly as an app
# does — DT_NEEDED libandroid.so — instead of only bionic libc.
ACL_LIBANDROID=""
for cand in "${ACL_BIONIC_SYSROOT:-}/libandroid.so" "$OUT/../bionic/libandroid.so" \
            "$(dirname "$0")/../build/bionic-runtime/bionic/libandroid.so"; do
  [ -f "$cand" ] && { ACL_LIBANDROID="$cand"; break; }
done
if [ -z "$ACL_LIBANDROID" ]; then
  # The fixture calls ALooper, so it must link a4l's libandroid.so — building without it yields a
  # .so with an unresolvable ALooper_prepare, which fails at dlopen rather than here.
  echo "MISSING: libandroid.so. Stage a bionic runtime first (tools/stage-bionic-runtime.sh)" >&2
  echo "         and point ACL_BIONIC_SYSROOT at its bionic/ dir." >&2
  exit 1
fi

# --- The bionic-ABI NDK library (what an app ships in lib/x86_64/) ---
cat >"$OUT/ndktest.c" <<'EOF'
// SPDX-License-Identifier: Apache-2.0
// Provenance: original acl spike fixture (generated). No GPL-3.0 sources.
#include <jni.h>
#include <unistd.h>
#include <android/log.h>
#include <SLES/OpenSLES.h>          // for openslesRecord
#include <SLES/OpenSLES_Android.h>
typedef struct ALooper ALooper;
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_00024Nested_nestedAnswer(JNIEnv* e, jclass c) { return 77; }
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_nativeAnswer(JNIEnv* e, jclass c) {
  __android_log_print(ANDROID_LOG_INFO, "ndktest", "nativeAnswer called");
  return 42;
}
// Bidirectional %fs-boundary self-test. Writes a bionic thread-local (bionic's dynamic TLS, via
// %fs), calls back into glibc via cb (which must be trampolined to glibc %fs), then confirms the
// bionic thread-local survived the round trip. __thread avoids any libc header (the repro compiles
// against host headers). Expected via BionicRuntime::run_boundary_selftest with cb(x)=x*2: cb(x)+1000.
static __thread volatile int t_marker;
int acl_ndk_boundary(int (*cb)(int), int x) {
  t_marker = 7;                               // bionic TLS write (needs bionic %fs)
  int r = cb(x);                              // up-call into glibc (needs glibc %fs)
  return r + (t_marker == 7 ? 1000 : 0);      // bionic TLS intact after the round trip?
}
// A native bound via RegisterNatives (not name resolution) — the real JNI_OnLoad path. It makes a
// VALID varargs up-call: GetStaticMethodID + CallStaticIntMethod(helper, 20, 30) on its own class.
// Valid JNI, so it runs against a real JVM as well as the fake ART. Exercises the va_list->...V thunk.
static jint the_registered(JNIEnv* env, jclass clazz) {
  t_marker = 55;                              // bionic TLS under the down-call (bionic %fs)
  jmethodID mid = (*env)->GetStaticMethodID(env, clazz, "helper", "(II)I");
  jint sum = (*env)->CallStaticIntMethod(env, clazz, mid, 20, 30);  // varargs up-call -> 50
  return 4200 + sum;                          // expect 4250
}
// Two native threads, one after the other. Each attaches to the VM, calls Main.callBack(),
// which calls the native answer(), and detaches. callBack() is a call down from Java on a
// native thread, which is when a4l notes the thread's bionic TCB against the glibc-side donor
// the thread borrowed at attach. The first thread's detach gives that donor back to the pool
// and the second thread is given the same one. answer() calls back up (helper), so the second
// thread's round trip only works if its call down ran on ITS bionic TCB and not on the one
// the first thread left noted in the donor. The first thread stays alive, detached, until the
// second is done: were it to exit, the second thread's TCB could land at the address the
// first one's had, and the stale note would be right by accident. Returns what the second
// callBack() returned, 4250, or a negative number for the step that failed.
extern int pthread_create(long* t, const void* attr, void* (*fn)(void*), void* arg);
extern int pthread_join(long t, void** ret);
static JavaVM* g_reuse_vm;
static jclass g_reuse_class;
static volatile int g_reuse_first_done, g_reuse_release;
static void* reuse_thread(void* first) {
  JNIEnv* env = 0;
  if ((*g_reuse_vm)->AttachCurrentThread(g_reuse_vm, (void**)&env, 0) != JNI_OK) return (void*)-2;
  jmethodID mid = (*env)->GetStaticMethodID(env, g_reuse_class, "callBack", "()I");
  long r = mid ? (*env)->CallStaticIntMethod(env, g_reuse_class, mid) : -3;
  (*g_reuse_vm)->DetachCurrentThread(g_reuse_vm);
  if (first) {
    g_reuse_first_done = 1;
    while (!g_reuse_release) usleep(1000);
  }
  return (void*)r;
}
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_donorReuse(JNIEnv* env, jclass clazz) {
  if ((*env)->GetJavaVM(env, &g_reuse_vm) != JNI_OK) return -10;
  g_reuse_class = (jclass)(*env)->NewGlobalRef(env, clazz);
  long t = 0;
  void* ret = 0;
  long first = 0;
  void* first_ret = 0;
  if (pthread_create(&first, 0, reuse_thread, (void*)1) != 0) return -11;
  while (!g_reuse_first_done) usleep(1000);
  const int second = pthread_create(&t, 0, reuse_thread, 0) != 0 || pthread_join(t, &ret) != 0;
  g_reuse_release = 1;
  if (pthread_join(first, &first_ret) != 0 || (long)first_ret != 4250) return -13;
  if (second) return -12;
  (*env)->DeleteGlobalRef(env, g_reuse_class);
  return (jint)(long)ret;
}
// A native thread detaches twice, as a Unity worker does (once itself, once from its thread's
// exit): the second, from a thread not attached, is JNI_ERR, as ART answers it. Returns what
// the second detach returned, -1, or a number below -10 for the step that failed.
static void* detach_twice_thread(void* unused) {
  (void)unused;
  JNIEnv* env = 0;
  if ((*g_reuse_vm)->AttachCurrentThread(g_reuse_vm, (void**)&env, 0) != JNI_OK) return (void*)-12;
  if ((*g_reuse_vm)->DetachCurrentThread(g_reuse_vm) != JNI_OK) return (void*)-13;
  return (void*)(long)(*g_reuse_vm)->DetachCurrentThread(g_reuse_vm);
}
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_detachTwice(JNIEnv* env, jclass clazz) {
  (void)clazz;
  if ((*env)->GetJavaVM(env, &g_reuse_vm) != JNI_OK) return -10;
  long t = 0;
  void* ret = 0;
  if (pthread_create(&t, 0, detach_twice_thread, 0) != 0 || pthread_join(t, &ret) != 0)
    return -11;
  return (jint)(long)ret;
}
// One native thread attaches to the VM, calls Main.callBack() and detaches, 400 times over,
// as a library's own thread does that attaches for each call it makes into Java. ART
// protects a page at the low end of an attached thread's stack and leaves it protected when
// the thread detaches, so the thread has to be shown the same stack every time it attaches:
// shown one that starts above the page from the time before, it loses a page an attach,
// and with a 1 MiB stack ART turns it away as too small after about 250. Returns how many
// times it attached, called and detached, as a negative number if the last call did not
// return answer()'s 4250, or -10 or -11 for a step that failed before the thread ran.
enum { kNdktestCycles = 400 };
static JavaVM* g_cycle_vm;
static jclass g_cycle_class;
static volatile int g_cycle_done, g_cycle_last;
static void* cycle_thread(void* unused) {
  (void)unused;
  for (int i = 0; i < kNdktestCycles; i++) {
    JNIEnv* env = 0;
    if ((*g_cycle_vm)->AttachCurrentThread(g_cycle_vm, (void**)&env, 0) != JNI_OK || !env) break;
    jmethodID mid = (*env)->GetStaticMethodID(env, g_cycle_class, "callBack", "()I");
    g_cycle_last = mid ? (*env)->CallStaticIntMethod(env, g_cycle_class, mid) : -3;
    (*g_cycle_vm)->DetachCurrentThread(g_cycle_vm);
    g_cycle_done = i + 1;
  }
  return 0;
}
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_attachCycles(JNIEnv* env, jclass clazz) {
  if ((*env)->GetJavaVM(env, &g_cycle_vm) != JNI_OK) return -10;
  g_cycle_class = (jclass)(*env)->NewGlobalRef(env, clazz);
  long t = 0;
  const int failed = pthread_create(&t, 0, cycle_thread, 0) != 0 || pthread_join(t, 0) != 0;
  (*env)->DeleteGlobalRef(env, g_cycle_class);
  if (failed) return -11;
  return g_cycle_last == 4250 ? g_cycle_done : -g_cycle_done;
}
// Installs a SIGSEGV handler of its own, as a crash reporter's native part does, and looks
// again a moment later. a4l's handler has to be back: ART takes faults it recovers from (the
// null checks in compiled code), and a reporter's handler in front of ART's treats the first
// of them as a crash and ends the process. The kernel's rt_sigaction is called directly, so
// the answer does not depend on which libc's struct sigaction this is compiled against.
// Returns 1 when the handler that was there before is there again, 0 when this library's is
// still in place, 2 for anything else, negative for a call that failed.
extern long syscall(long number, ...);
struct ndktest_ksigaction { void* handler; unsigned long flags; void* restorer; unsigned long mask; };
static void ndktest_own_handler(int sig) { (void)sig; }
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_handlerKept(JNIEnv* e, jclass c) {
  // rt_sigaction's number is the architecture's; the structure is the same on both.
#if defined(__aarch64__)
  enum { kRtSigaction = 134, kSigsegv = 11 };
#else
  enum { kRtSigaction = 13, kSigsegv = 11 };
#endif
  struct ndktest_ksigaction before = {0}, mine, now = {0};
  if (syscall(kRtSigaction, kSigsegv, (void*)0, &before, 8L) != 0) return -1;
  mine = before;                       // keeps the restorer and flags the kernel needs
  mine.handler = (void*)ndktest_own_handler;
  if (syscall(kRtSigaction, kSigsegv, &mine, (void*)0, 8L) != 0) return -2;
  usleep(300000);
  if (syscall(kRtSigaction, kSigsegv, (void*)0, &now, 8L) != 0) return -3;
  if (now.handler == (void*)ndktest_own_handler) return 0;
  return now.handler == before.handler ? 1 : 2;
}
// Bound by name. The UTC offset of local time now, in seconds: bionic's localtime_r, which
// takes the zone from TZ. bionic's struct tm (nine ints, then long tm_gmtoff, tm_zone).
struct ndktest_tm {
  int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
  long tm_gmtoff;
  const char* tm_zone;
};
extern long time(long* t);
extern struct ndktest_tm* localtime_r(const long* t, struct ndktest_tm* out);
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_localOffset(JNIEnv* e, jclass c) {
  long now = time(0);
  struct ndktest_tm tm;
  if (localtime_r(&now, &tm) == 0) return -99999;
  return (jint)tm.tm_gmtoff;
}
// Bound by name. Reads ro.build.version.sdk the way native code does. The symbol is libc's by
// link; a4l's libacl_sysprops.so comes ahead of libc in the lookup, and answers from the table
// the runtime gives android.os.SystemProperties. libc's own has no property area: 0.
extern int __system_property_get(const char* name, char* value);
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_sdkProperty(JNIEnv* e, jclass c) {
  char value[92] = "";
  int n = __system_property_get("ro.build.version.sdk", value), sdk = 0;
  for (int i = 0; i < n && value[i] >= '0' && value[i] <= '9'; i++) sdk = sdk * 10 + (value[i] - '0');
  return sdk;
}
// Bound by name. The variables Main set through Os.setenv, as native code reads them (bionic's
// getenv): 1 for ACL_NDK_ENV_EARLY=early (set before the load, not overwritten after it), 2
// for ACL_NDK_ENV_LATE=late (set after), 4 for ACL_NDK_ENV_GONE unset. 7 when all hold.
extern char* getenv(const char* name);
extern int strcmp(const char* a, const char* b);
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_envSeen(JNIEnv* e, jclass c) {
  const char* early = getenv("ACL_NDK_ENV_EARLY");
  const char* late = getenv("ACL_NDK_ENV_LATE");
  return (early && strcmp(early, "early") == 0 ? 1 : 0) | (late && strcmp(late, "late") == 0 ? 2 : 0) |
         (getenv("ACL_NDK_ENV_GONE") == 0 ? 4 : 0);
}
// Bound by name. Plays through a4l's libaaudio.so the way an engine does: opens the library
// itself, makes a 48 kHz stereo 16-bit output with a data callback, runs it for 300 ms and
// stops it. The callback fills silence and counts. Returns the number of callbacks, which is
// positive only if the stream opened, started and was fed; a negative step code otherwise.
extern void* dlopen(const char* name, int flags);
extern void* dlsym(void* handle, const char* name);
static volatile int ndktest_aaudio_calls;
static volatile int ndktest_aaudio_frames;
static volatile int ndktest_aaudio_last;
static int ndktest_aaudio_cb(void* stream, void* user, void* data, int frames) {
  (void)stream; (void)user;
  short* pcm = (short*)data;
  for (int i = 0; i < frames * 2; i++) pcm[i] = 0;
  ndktest_aaudio_calls++;
  ndktest_aaudio_frames += frames;
  ndktest_aaudio_last = frames;
  return 0;                                   // AAUDIO_CALLBACK_RESULT_CONTINUE
}
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_aaudioPlay(JNIEnv* e, jclass c) {
  void* lib = dlopen("libaaudio.so", 2);
  if (!lib) return -1;
#define NDKTEST_SYM(name) void* name = dlsym(lib, "AAudio" #name); if (!name) return -2
  NDKTEST_SYM(_createStreamBuilder); NDKTEST_SYM(StreamBuilder_setSampleRate);
  NDKTEST_SYM(StreamBuilder_setChannelCount); NDKTEST_SYM(StreamBuilder_setFormat);
  NDKTEST_SYM(StreamBuilder_setDataCallback); NDKTEST_SYM(StreamBuilder_openStream);
  NDKTEST_SYM(StreamBuilder_delete); NDKTEST_SYM(Stream_requestStart);
  NDKTEST_SYM(Stream_requestStop); NDKTEST_SYM(Stream_getState);
  NDKTEST_SYM(Stream_getFramesWritten); NDKTEST_SYM(Stream_close);
#undef NDKTEST_SYM
  void* builder = 0; void* stream = 0;
  if (((int (*)(void**))_createStreamBuilder)(&builder) != 0) return -3;
  ((void (*)(void*, int))StreamBuilder_setSampleRate)(builder, 48000);
  ((void (*)(void*, int))StreamBuilder_setChannelCount)(builder, 2);
  ((void (*)(void*, int))StreamBuilder_setFormat)(builder, 1);          // AAUDIO_FORMAT_PCM_I16
  ((void (*)(void*, void*, void*))StreamBuilder_setDataCallback)(builder, ndktest_aaudio_cb, 0);
  if (((int (*)(void*, void**))StreamBuilder_openStream)(builder, &stream) != 0) return -4;
  ((int (*)(void*))StreamBuilder_delete)(builder);
  if (((int (*)(void*))Stream_requestStart)(stream) != 0) return -5;
  if (((int (*)(void*))Stream_getState)(stream) != 4) return -6;        // STARTED
  usleep(300000);
  if (((int (*)(void*))Stream_requestStop)(stream) != 0) return -7;
  if (((int (*)(void*))Stream_getState)(stream) != 10) return -8;       // STOPPED
  const int calls = ndktest_aaudio_calls;
  // Everything the callback supplied was queued, and nothing came after the stop. The stop
  // may find the last buffer waiting for room, and a write let go by a stop may be short:
  // it takes the rest if it wakes after the stop has emptied the queue, and nothing more if
  // it wakes before. The counts were equal on x86_64 and differed under qemu-aarch64.
  const long long written = ((long long (*)(void*))Stream_getFramesWritten)(stream);
  if (written > ndktest_aaudio_frames ||
      written < ndktest_aaudio_frames - ndktest_aaudio_last) return -9;
  usleep(50000);
  if (ndktest_aaudio_calls != calls) return -10;
  if (((int (*)(void*))Stream_close)(stream) != 0) return -11;
  return calls;
}
// Bound by name. Records through a4l's libOpenSLES.so the way a voice recorder does: makes an
// engine, then a 16 kHz mono 16-bit recorder with two 20 ms buffers in an Android simple buffer
// queue, records for 300 ms and stops. The callback checks its buffer was written over and
// queues it again. Returns the number of callbacks, or a negative step code.
static volatile int ndktest_sl_calls;
static volatile int ndktest_sl_unwritten;
static short ndktest_sl_buf[2][320];
static void ndktest_sl_mark(short* b) { for (int i = 0; i < 320; i++) b[i] = 0x5555; }
static void ndktest_sl_cb(SLAndroidSimpleBufferQueueItf q, void* ctx) {
  (void)ctx;
  short* b = ndktest_sl_buf[ndktest_sl_calls % 2];     // filled in the order queued
  for (int i = 0; i < 320; i++) if (b[i] == 0x5555) { ndktest_sl_unwritten++; break; }
  ndktest_sl_mark(b);
  ndktest_sl_calls++;
  (*q)->Enqueue(q, b, sizeof ndktest_sl_buf[0]);
}
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_openslesRecord(JNIEnv* e, jclass c) {
  void* lib = dlopen("libOpenSLES.so", 2);
  if (!lib) return -1;
  SLresult (*create)(SLObjectItf*, SLuint32, const SLEngineOption*, SLuint32,
                     const SLInterfaceID*, const SLboolean*) = dlsym(lib, "slCreateEngine");
#define NDKTEST_IID(name) \
  SLInterfaceID* p##name = dlsym(lib, "SL_IID_" #name); if (!p##name || !*p##name) return -2; \
  const SLInterfaceID name = *p##name
  NDKTEST_IID(ENGINE); NDKTEST_IID(RECORD); NDKTEST_IID(ANDROIDSIMPLEBUFFERQUEUE);
  NDKTEST_IID(ANDROIDCONFIGURATION); NDKTEST_IID(PLAY);
#undef NDKTEST_IID
  if (!create) return -2;
  SLObjectItf eng = 0; SLEngineItf engine = 0;
  if (create(&eng, 0, 0, 0, 0, 0) != SL_RESULT_SUCCESS || !eng) return -3;
  if ((*eng)->GetInterface(eng, ENGINE, &engine) != SL_RESULT_PRECONDITIONS_VIOLATED) return -4;
  if ((*eng)->Realize(eng, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) return -5;
  if ((*eng)->GetInterface(eng, ENGINE, &engine) != SL_RESULT_SUCCESS || !engine) return -6;
  if ((*eng)->GetInterface(eng, PLAY, &engine) != SL_RESULT_FEATURE_UNSUPPORTED) return -7;
  (*eng)->GetInterface(eng, ENGINE, &engine);

  SLObjectItf mix = 0, player = (SLObjectItf)1;
  if ((*engine)->CreateOutputMix(engine, &mix, 0, 0, 0) != SL_RESULT_SUCCESS || !mix) return -8;
  if ((*mix)->Realize(mix, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) return -9;
  (*mix)->Destroy(mix);
  // A player needs a source and a sink.
  if ((*engine)->CreateAudioPlayer(engine, &player, 0, 0, 0, 0, 0) != SL_RESULT_PARAMETER_INVALID
      || player) return -10;

  SLDataLocator_IODevice dev = {SL_DATALOCATOR_IODEVICE, SL_IODEVICE_AUDIOINPUT,
                                SL_DEFAULTDEVICEID_AUDIOINPUT, 0};
  SLDataSource src = {&dev, 0};
  SLDataLocator_AndroidSimpleBufferQueue loc = {SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, 2};
  SLDataFormat_PCM fmt = {SL_DATAFORMAT_PCM, 1, SL_SAMPLINGRATE_16, SL_PCMSAMPLEFORMAT_FIXED_16,
                          SL_PCMSAMPLEFORMAT_FIXED_16, SL_SPEAKER_FRONT_CENTER,
                          SL_BYTEORDER_LITTLEENDIAN};
  SLDataSink snk = {&loc, &fmt};
  const SLInterfaceID ids[3] = {ANDROIDSIMPLEBUFFERQUEUE, ANDROIDCONFIGURATION, PLAY};
  const SLboolean need_play[3] = {SL_BOOLEAN_TRUE, SL_BOOLEAN_TRUE, SL_BOOLEAN_TRUE};
  const SLboolean want_play[3] = {SL_BOOLEAN_TRUE, SL_BOOLEAN_TRUE, SL_BOOLEAN_FALSE};
  SLObjectItf rec = 0;
  // An interface a recorder does not have: fatal when required, left out when not.
  if ((*engine)->CreateAudioRecorder(engine, &rec, &src, &snk, 3, ids, need_play)
      != SL_RESULT_FEATURE_UNSUPPORTED || rec) return -11;
  fmt.bitsPerSample = fmt.containerSize = SL_PCMSAMPLEFORMAT_FIXED_8;
  if ((*engine)->CreateAudioRecorder(engine, &rec, &src, &snk, 3, ids, want_play)
      != SL_RESULT_CONTENT_UNSUPPORTED || rec) return -12;
  fmt.bitsPerSample = fmt.containerSize = SL_PCMSAMPLEFORMAT_FIXED_16;
  if ((*engine)->CreateAudioRecorder(engine, &rec, &src, &snk, 3, ids, want_play)
      != SL_RESULT_SUCCESS || !rec) return -13;
  // The configuration is there before Realize, where a voice app sets its preset.
  SLAndroidConfigurationItf early = 0;
  const SLuint32 voice = SL_ANDROID_RECORDING_PRESET_VOICE_COMMUNICATION;
  if ((*rec)->GetInterface(rec, ANDROIDCONFIGURATION, &early) != SL_RESULT_SUCCESS || !early ||
      (*early)->SetConfiguration(early, SL_ANDROID_KEY_RECORDING_PRESET, &voice, sizeof voice)
      != SL_RESULT_SUCCESS) return -50;
  if ((*rec)->Realize(rec, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) return -14;
  SLRecordItf record = 0; SLAndroidSimpleBufferQueueItf q = 0; SLAndroidConfigurationItf cfg = 0;
  if ((*rec)->GetInterface(rec, RECORD, &record) != SL_RESULT_SUCCESS ||
      (*rec)->GetInterface(rec, ANDROIDSIMPLEBUFFERQUEUE, &q) != SL_RESULT_SUCCESS ||
      (*rec)->GetInterface(rec, ANDROIDCONFIGURATION, &cfg) != SL_RESULT_SUCCESS) return -15;
  const SLuint32 preset = SL_ANDROID_RECORDING_PRESET_VOICE_COMMUNICATION;
  if ((*cfg)->SetConfiguration(cfg, SL_ANDROID_KEY_RECORDING_PRESET, &preset, sizeof preset)
      != SL_RESULT_SUCCESS) return -16;
  if ((*q)->RegisterCallback(q, ndktest_sl_cb, 0) != SL_RESULT_SUCCESS) return -17;
  ndktest_sl_mark(ndktest_sl_buf[0]); ndktest_sl_mark(ndktest_sl_buf[1]);
  if ((*q)->Enqueue(q, ndktest_sl_buf[0], sizeof ndktest_sl_buf[0]) != SL_RESULT_SUCCESS ||
      (*q)->Enqueue(q, ndktest_sl_buf[1], sizeof ndktest_sl_buf[1]) != SL_RESULT_SUCCESS) return -18;
  // The queue holds the two the recorder was made for.
  if ((*q)->Enqueue(q, ndktest_sl_buf[0], sizeof ndktest_sl_buf[0])
      != SL_RESULT_BUFFER_INSUFFICIENT) return -19;
  // Nothing is filled before the recorder is started.
  usleep(60000);
  if (ndktest_sl_calls != 0) return -20;
  if ((*record)->SetRecordState(record, SL_RECORDSTATE_RECORDING) != SL_RESULT_SUCCESS) return -21;
  usleep(300000);
  if ((*record)->SetRecordState(record, SL_RECORDSTATE_STOPPED) != SL_RESULT_SUCCESS) return -22;
  usleep(50000);                               // a callback under way at the stop has ended
  const int calls = ndktest_sl_calls;
  SLuint32 state = 99; SLmillisecond ms = 0; SLAndroidSimpleBufferQueueState qs = {99, 99};
  if ((*record)->GetRecordState(record, &state) != SL_RESULT_SUCCESS ||
      state != SL_RECORDSTATE_STOPPED) return -23;
  if ((*q)->GetState(q, &qs) != SL_RESULT_SUCCESS || qs.index != (SLuint32)calls ||
      qs.count != 2) return -24;
  // Every buffer handed back was 20 ms, and at most one more was part filled.
  if ((*record)->GetPosition(record, &ms) != SL_RESULT_SUCCESS ||
      ms < (SLmillisecond)calls * 20 || ms > (SLmillisecond)(calls + 1) * 20) return -25;
  usleep(50000);
  if (ndktest_sl_calls != calls) return -26;   // and nothing came after the stop
  if (ndktest_sl_unwritten) return -27;
  if ((*q)->Clear(q) != SL_RESULT_SUCCESS || (*q)->GetState(q, &qs) != SL_RESULT_SUCCESS ||
      qs.count != 0) return -28;
  (*rec)->Destroy(rec);
  (*eng)->Destroy(eng);
  return calls;
}
// Bound by name. Plays through a4l's libOpenSLES.so the way a game or a voice player does: a
// 48 kHz stereo 16-bit player with two 10 ms buffers in a buffer queue, to an output mix. Plays
// 300 ms, pauses, plays 100 ms more and stops. The callback queues its buffer again. Returns
// the number of callbacks, or a negative step code.
static volatile int ndktest_slp_calls;
static short ndktest_slp_buf[2][960];
static void ndktest_slp_cb(SLAndroidSimpleBufferQueueItf q, void* ctx) {
  (void)ctx;
  short* b = ndktest_slp_buf[ndktest_slp_calls % 2];
  ndktest_slp_calls++;
  (*q)->Enqueue(q, b, sizeof ndktest_slp_buf[0]);
}
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_openslesPlay(JNIEnv* e, jclass c) {
  void* lib = dlopen("libOpenSLES.so", 2);
  if (!lib) return -1;
  SLresult (*create)(SLObjectItf*, SLuint32, const SLEngineOption*, SLuint32,
                     const SLInterfaceID*, const SLboolean*) = dlsym(lib, "slCreateEngine");
#define NDKTEST_IID(name) \
  SLInterfaceID* p##name = dlsym(lib, "SL_IID_" #name); if (!p##name || !*p##name) return -2; \
  const SLInterfaceID name = *p##name
  NDKTEST_IID(ENGINE); NDKTEST_IID(PLAY); NDKTEST_IID(BUFFERQUEUE); NDKTEST_IID(VOLUME);
  NDKTEST_IID(EFFECTSEND); NDKTEST_IID(RECORD); NDKTEST_IID(ANDROIDEFFECTCAPABILITIES);
  NDKTEST_IID(PLAYBACKRATE);
#undef NDKTEST_IID
  if (!create) return -2;
  SLObjectItf eng = 0, mix = 0, pl = 0; SLEngineItf engine = 0;
  // The engine is made with its effect list required, as Teams' calling engine makes it.
  const SLInterfaceID eng_ids[1] = {ANDROIDEFFECTCAPABILITIES};
  const SLboolean eng_need[1] = {SL_BOOLEAN_TRUE};
  if (create(&eng, 0, 0, 1, eng_ids, eng_need) != SL_RESULT_SUCCESS || !eng) return -3;
  if ((*eng)->Realize(eng, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS ||
      (*eng)->GetInterface(eng, ENGINE, &engine) != SL_RESULT_SUCCESS) return -4;
  SLAndroidEffectCapabilitiesItf fx = 0;
  SLuint32 effects = 99;
  if ((*eng)->GetInterface(eng, ANDROIDEFFECTCAPABILITIES, &fx) != SL_RESULT_SUCCESS || !fx ||
      (*fx)->QueryNumEffects(fx, &effects) != SL_RESULT_SUCCESS || effects != 0) return -40;
  if ((*engine)->CreateOutputMix(engine, &mix, 0, 0, 0) != SL_RESULT_SUCCESS ||
      (*mix)->Realize(mix, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) return -5;

  SLDataLocator_AndroidSimpleBufferQueue loc = {SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, 2};
  SLDataFormat_PCM fmt = {SL_DATAFORMAT_PCM, 2, SL_SAMPLINGRATE_48, SL_PCMSAMPLEFORMAT_FIXED_16,
                          SL_PCMSAMPLEFORMAT_FIXED_16,
                          SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT,
                          SL_BYTEORDER_LITTLEENDIAN};
  SLDataSource src = {&loc, &fmt};
  SLDataLocator_OutputMix out = {SL_DATALOCATOR_OUTPUTMIX, mix};
  SLDataSink snk = {&out, 0};
  const SLInterfaceID ids[3] = {BUFFERQUEUE, VOLUME, PLAYBACKRATE};
  const SLboolean need_fx[3] = {SL_BOOLEAN_TRUE, SL_BOOLEAN_TRUE, SL_BOOLEAN_TRUE};
  const SLboolean want_fx[3] = {SL_BOOLEAN_TRUE, SL_BOOLEAN_TRUE, SL_BOOLEAN_FALSE};
  // An interface a player does not have: fatal when required, left out when not.
  if ((*engine)->CreateAudioPlayer(engine, &pl, &src, &snk, 3, ids, need_fx)
      != SL_RESULT_FEATURE_UNSUPPORTED || pl) return -6;
  // A file to decode is not something this player plays.
  SLDataLocator_URI uri = {SL_DATALOCATOR_URI, (SLchar*)"file:///nothing.ogg"};
  SLDataSource from_uri = {&uri, &fmt};
  if ((*engine)->CreateAudioPlayer(engine, &pl, &from_uri, &snk, 3, ids, want_fx)
      != SL_RESULT_CONTENT_UNSUPPORTED || pl) return -7;
  // Nor 8-bit PCM, and the sink has to be an output mix this library made.
  fmt.bitsPerSample = fmt.containerSize = SL_PCMSAMPLEFORMAT_FIXED_8;
  if ((*engine)->CreateAudioPlayer(engine, &pl, &src, &snk, 3, ids, want_fx)
      != SL_RESULT_CONTENT_UNSUPPORTED || pl) return -8;
  fmt.bitsPerSample = fmt.containerSize = SL_PCMSAMPLEFORMAT_FIXED_16;
  out.outputMix = eng;
  if ((*engine)->CreateAudioPlayer(engine, &pl, &src, &snk, 3, ids, want_fx)
      != SL_RESULT_PARAMETER_INVALID || pl) return -9;
  out.outputMix = mix;
  if ((*engine)->CreateAudioPlayer(engine, &pl, &src, &snk, 3, ids, want_fx)
      != SL_RESULT_SUCCESS || !pl) return -10;
  if ((*pl)->Realize(pl, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) return -11;
  SLPlayItf play = 0; SLAndroidSimpleBufferQueueItf q = 0; SLVolumeItf vol = 0; void* none = 0;
  if ((*pl)->GetInterface(pl, PLAY, &play) != SL_RESULT_SUCCESS ||
      (*pl)->GetInterface(pl, BUFFERQUEUE, &q) != SL_RESULT_SUCCESS ||
      (*pl)->GetInterface(pl, VOLUME, &vol) != SL_RESULT_SUCCESS) return -12;
  if ((*pl)->GetInterface(pl, RECORD, &none) != SL_RESULT_FEATURE_UNSUPPORTED ||
      (*pl)->GetInterface(pl, EFFECTSEND, &none) != SL_RESULT_FEATURE_UNSUPPORTED ||
      (*pl)->GetInterface(pl, PLAYBACKRATE, &none) != SL_RESULT_FEATURE_UNSUPPORTED) return -13;
  // A player made with its effect send required, as Teams' calling engine makes each one:
  // there is no effect to send to, and the direct level is kept.
  {
    SLObjectItf sp = 0; SLEffectSendItf send = 0; SLmillibel direct = 0;
    const SLInterfaceID sids[2] = {BUFFERQUEUE, EFFECTSEND};
    const SLboolean sneed[2] = {SL_BOOLEAN_TRUE, SL_BOOLEAN_TRUE};
    if ((*engine)->CreateAudioPlayer(engine, &sp, &src, &snk, 2, sids, sneed)
        != SL_RESULT_SUCCESS || !sp) return -51;
    if ((*sp)->Realize(sp, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS ||
        (*sp)->GetInterface(sp, EFFECTSEND, &send) != SL_RESULT_SUCCESS || !send) return -52;
    if ((*send)->SetDirectLevel(send, -600) != SL_RESULT_SUCCESS ||
        (*send)->GetDirectLevel(send, &direct) != SL_RESULT_SUCCESS || direct != -600 ||
        (*send)->EnableEffectSend(send, mix, SL_BOOLEAN_TRUE, 0)
        != SL_RESULT_PARAMETER_INVALID) return -53;
    (*sp)->Destroy(sp);
  }

  SLmillibel mb = 1; SLboolean muted = SL_BOOLEAN_TRUE;
  if ((*vol)->GetMaxVolumeLevel(vol, &mb) != SL_RESULT_SUCCESS || mb != 0) return -14;
  if ((*vol)->SetVolumeLevel(vol, 100) != SL_RESULT_PARAMETER_INVALID) return -15;
  if ((*vol)->SetVolumeLevel(vol, -600) != SL_RESULT_SUCCESS ||
      (*vol)->GetVolumeLevel(vol, &mb) != SL_RESULT_SUCCESS || mb != -600) return -16;
  if ((*vol)->SetMute(vol, SL_BOOLEAN_TRUE) != SL_RESULT_SUCCESS ||
      (*vol)->SetMute(vol, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS ||
      (*vol)->GetMute(vol, &muted) != SL_RESULT_SUCCESS || muted) return -17;

  if ((*q)->RegisterCallback(q, ndktest_slp_cb, 0) != SL_RESULT_SUCCESS) return -18;
  if ((*q)->Enqueue(q, ndktest_slp_buf[0], sizeof ndktest_slp_buf[0]) != SL_RESULT_SUCCESS ||
      (*q)->Enqueue(q, ndktest_slp_buf[1], sizeof ndktest_slp_buf[1]) != SL_RESULT_SUCCESS)
    return -19;
  if ((*q)->Enqueue(q, ndktest_slp_buf[0], sizeof ndktest_slp_buf[0])
      != SL_RESULT_BUFFER_INSUFFICIENT) return -20;
  usleep(60000);
  if (ndktest_slp_calls != 0) return -21;      // nothing is played before the start
  if ((*play)->SetPlayState(play, SL_PLAYSTATE_PLAYING) != SL_RESULT_SUCCESS) return -22;
  usleep(300000);
  if ((*play)->SetPlayState(play, SL_PLAYSTATE_PAUSED) != SL_RESULT_SUCCESS) return -23;
  usleep(50000);                               // a callback under way at the pause has ended
  const int paused_at = ndktest_slp_calls;
  SLuint32 state = 99; SLmillisecond ms = 0; SLAndroidSimpleBufferQueueState qs = {99, 99};
  if ((*play)->GetPlayState(play, &state) != SL_RESULT_SUCCESS ||
      state != SL_PLAYSTATE_PAUSED) return -24;
  if ((*q)->GetState(q, &qs) != SL_RESULT_SUCCESS || qs.index != (SLuint32)paused_at ||
      qs.count != 2) return -25;
  // Every buffer handed back was 10 ms, and at most one more was part played.
  if ((*play)->GetPosition(play, &ms) != SL_RESULT_SUCCESS ||
      ms < (SLmillisecond)paused_at * 10 || ms > (SLmillisecond)(paused_at + 1) * 10) return -26;
  usleep(50000);
  if (ndktest_slp_calls != paused_at) return -27;   // and nothing while paused
  if ((*play)->SetPlayState(play, SL_PLAYSTATE_PLAYING) != SL_RESULT_SUCCESS) return -28;
  usleep(100000);
  if ((*play)->SetPlayState(play, SL_PLAYSTATE_STOPPED) != SL_RESULT_SUCCESS) return -29;
  usleep(50000);
  const int calls = ndktest_slp_calls;
  if (calls <= paused_at) return -30;          // it went on after the pause
  if ((*q)->Clear(q) != SL_RESULT_SUCCESS || (*q)->GetState(q, &qs) != SL_RESULT_SUCCESS ||
      qs.count != 0) return -31;
  (*pl)->Destroy(pl);
  (*mix)->Destroy(mix);
  (*eng)->Destroy(eng);
  return calls;
}
// Bound by name. Eight threads attach and each calls RegisterNatives 500 times, as an app's
// libraries do when several are loaded at once. a4l keeps a record of every registration; the
// record was unguarded. Returns the registrations made, 4000, or a negative step code.
static JavaVM* ndktest_storm_vm;
static jclass ndktest_storm_class;
static jint ndktest_storm_target(JNIEnv* e, jclass c) { (void)e; (void)c; return 7; }
static void* ndktest_storm_thread(void* arg) {
  (void)arg;
  JNIEnv* env = 0;
  if ((*ndktest_storm_vm)->AttachCurrentThread(ndktest_storm_vm, (void**)&env, 0) != JNI_OK)
    return (void*)-1;
  const JNINativeMethod m = {"stormTarget", "()I", (void*)ndktest_storm_target};
  long made = 0;
  for (int i = 0; i < 500; i++)
    if ((*env)->RegisterNatives(env, ndktest_storm_class, &m, 1) == JNI_OK) made++;
  (*ndktest_storm_vm)->DetachCurrentThread(ndktest_storm_vm);
  return (void*)made;
}
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_registerStorm(JNIEnv* e, jclass c) {
  if ((*e)->GetJavaVM(e, &ndktest_storm_vm) != JNI_OK) return -1;
  ndktest_storm_class = (*e)->NewGlobalRef(e, c);
  if (!ndktest_storm_class) return -2;
  long threads[8];
  for (int i = 0; i < 8; i++)
    if (pthread_create(&threads[i], 0, ndktest_storm_thread, 0) != 0) return -3;
  long total = 0;
  for (int i = 0; i < 8; i++) {
    void* ret = 0;
    if (pthread_join(threads[i], &ret) != 0 || (long)ret < 0) return -4;
    total += (long)ret;
  }
  return (jint)total;
}
// Bound by name. A thread watches the JNIEnv's and the JavaVM's functions from watchTables(true)
// to watchTables(false), while Java loads libraries: they must stay as they are. a4l filled its
// tables again at each load, and for a moment they held ART's functions, which must not be called
// from bionic. Returns the times a function was another one, or a negative step code.
static volatile int ndktest_watch_on;
static volatile int ndktest_watch_seen;
static long ndktest_watch_id;
static void* ndktest_watch_thread(void* arg) {
  JNIEnv* env = (JNIEnv*)arg;
  void* const volatile* slot = (void* const volatile*)&(*env)->SetDoubleArrayRegion;
  void* const volatile* get = (void* const volatile*)&(*ndktest_storm_vm)->GetEnv;
  void* const was = *slot;
  void* const got = *get;
  long changed = 0;
  ndktest_watch_seen = 1;
  while (ndktest_watch_on)
    if (*slot != was || *get != got) changed++;
  return (void*)changed;
}
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_watchTables(JNIEnv* e, jclass c, jboolean on) {
  (void)c;
  if (on) {
    if ((*e)->GetJavaVM(e, &ndktest_storm_vm) != JNI_OK) return -1;
    ndktest_watch_on = 1;
    ndktest_watch_seen = 0;
    if (pthread_create(&ndktest_watch_id, 0, ndktest_watch_thread, e) != 0) return -2;
    while (!ndktest_watch_seen) {}
    return 0;
  }
  void* ret = 0;
  ndktest_watch_on = 0;
  if (pthread_join(ndktest_watch_id, &ret) != 0) return -3;
  return (jint)(long)ret;
}
// Decoy for the bind-by-name path: an EXPORTED Java_<class>_answer, while JNI_OnLoad below ALSO
// RegisterNatives-binds answer() to the_registered (4250). A RegisterNatives binding is the app's
// explicit choice and must win, so acl's name binding has to skip methods JNI_OnLoad already
// registered (BionicRuntime::was_registered). If it ever stops doing so, this 9999 silently
// replaces the real implementation and the end-to-end test's answer()=4250 catches it.
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_answer(JNIEnv* e, jclass c) { return 9999; }
// Exercises acl's libandroid.so (staged by tools/stage-bionic-runtime.sh) the way a real engine
// does: prepare a looper, register a pipe on it, wake it through that pipe, and poll. Flutter's
// engine threads each run exactly this pattern over real fds. Returns 55 iff pollOnce reported OUR
// registration back (the ident + the fd we added), which is what makes it a real epoll round trip
// and not just a linkable symbol.
extern ALooper* ALooper_prepare(int opts);
extern ALooper* ALooper_forThread(void);
extern int ALooper_addFd(ALooper* l, int fd, int ident, int events,
                         int (*cb)(int, int, void*), void* data);
extern int ALooper_pollOnce(int timeoutMillis, int* outFd, int* outEvents, void** outData);
extern int ALooper_removeFd(ALooper* l, int fd);
extern void ALooper_wake(ALooper* l);
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_looperTest(JNIEnv* e, jclass c) {
  ALooper* l = ALooper_prepare(1 /*ALOOPER_PREPARE_ALLOW_NON_CALLBACKS*/);
  if (!l || ALooper_forThread() != l) return -1;   // prepare must be idempotent per thread
  int fds[2];
  if (pipe(fds) != 0) return -2;
  if (ALooper_addFd(l, fds[0], 7 /*ident*/, 1 /*ALOOPER_EVENT_INPUT*/, NULL, (void*)0x1234) != 1)
    return -3;
  // Nothing is readable yet: the looper must time out rather than invent an event.
  if (ALooper_pollOnce(0, NULL, NULL, NULL) != -3 /*ALOOPER_POLL_TIMEOUT*/) return -4;
  // ALooper_wake must break a poll and report WAKE, distinctly from our fd.
  ALooper_wake(l);
  if (ALooper_pollOnce(1000, NULL, NULL, NULL) != -1 /*ALOOPER_POLL_WAKE*/) return -5;
  if (write(fds[1], "x", 1) != 1) return -6;
  int out_fd = -1, out_events = 0;
  void* out_data = NULL;
  const int r = ALooper_pollOnce(1000, &out_fd, &out_events, &out_data);
  ALooper_removeFd(l, fds[0]);
  close(fds[0]);
  close(fds[1]);
  if (r != 7 || out_fd != fds[0] || !(out_events & 1) || out_data != (void*)0x1234) return -7;
  return 55;
}
// Exercises acl's NDK sensor API (android/sensor.h) the way Unity's libunity.so does when it
// starts: list the sensors, ask each one's name, vendor, type and resolution, and check an event
// queue for events. acl has no sensors on this path (the Java SensorManager has them), so the
// list is empty and the queue has nothing; each call must exist and say so. Returns 66.
typedef struct ASensorManager ASensorManager;
typedef struct ASensor ASensor;
typedef struct ASensorEventQueue ASensorEventQueue;
typedef ASensor const* const* ASensorList;
extern ASensorManager* ASensorManager_getInstance(void);
extern int ASensorManager_getSensorList(ASensorManager* m, ASensorList* list);
extern const ASensor* ASensorManager_getDefaultSensor(ASensorManager* m, int type);
extern ASensorEventQueue* ASensorManager_createEventQueue(ASensorManager* m, ALooper* l,
                                                          int ident,
                                                          int (*cb)(int, int, void*),
                                                          void* data);
extern int ASensorManager_destroyEventQueue(ASensorManager* m, ASensorEventQueue* q);
extern int ASensorEventQueue_hasEvents(ASensorEventQueue* q);
extern const char* ASensor_getName(const ASensor* s);
extern const char* ASensor_getVendor(const ASensor* s);
extern int ASensor_getType(const ASensor* s);
extern float ASensor_getResolution(const ASensor* s);
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_sensorTest(JNIEnv* e, jclass c) {
  ASensorManager* m = ASensorManager_getInstance();
  if (!m) return -1;
  ASensorList list = NULL;
  if (ASensorManager_getSensorList(m, &list) != 0 || list == NULL) return -2;
  if (ASensorManager_getDefaultSensor(m, 1 /*ASENSOR_TYPE_ACCELEROMETER*/) != NULL) return -3;
  ASensorEventQueue* q = ASensorManager_createEventQueue(m, ALooper_prepare(1), 3, NULL, NULL);
  if (!q) return -4;
  const int has = ASensorEventQueue_hasEvents(q);
  ASensorManager_destroyEventQueue(m, q);
  if (has != 0) return -5;
  // A sensor the list gave none of, as getDefaultSensor's NULL: named nothing, of no type.
  if (ASensor_getType(NULL) != -1 /*ASENSOR_TYPE_INVALID*/ || ASensor_getName(NULL) == NULL ||
      ASensor_getVendor(NULL) == NULL || ASensor_getResolution(NULL) != 0.0f)
    return -6;
  return 66;
}
// The performance hint calls a renderer makes when it starts (Filament's, in Google Maps): weak,
// as an app links them, so a missing one is a null address here as it is there. a4l has no
// manager to give. Returns 33, or a negative number for the step that failed.
typedef struct APerformanceHintManager APerformanceHintManager;
typedef struct APerformanceHintSession APerformanceHintSession;
#define WEAK __attribute__((weak))
extern WEAK APerformanceHintManager* APerformanceHint_getManager(void);
extern WEAK APerformanceHintSession* APerformanceHint_createSession(APerformanceHintManager* m,
                                                                    const int* tids, size_t n,
                                                                    long long target);
extern WEAK long long APerformanceHint_getPreferredUpdateRateNanos(APerformanceHintManager* m);
extern WEAK int APerformanceHint_updateTargetWorkDuration(APerformanceHintSession* s, long long ns);
extern WEAK int APerformanceHint_reportActualWorkDuration(APerformanceHintSession* s, long long ns);
extern WEAK void APerformanceHint_closeSession(APerformanceHintSession* s);
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_perfHintTest(JNIEnv* e, jclass c) {
  if (!APerformanceHint_getManager || !APerformanceHint_createSession ||
      !APerformanceHint_getPreferredUpdateRateNanos || !APerformanceHint_updateTargetWorkDuration ||
      !APerformanceHint_reportActualWorkDuration || !APerformanceHint_closeSession)
    return -1;
  const int tid = gettid();
  if (APerformanceHint_getManager() != NULL) return -2;
  if (APerformanceHint_createSession(NULL, &tid, 1, 16666666) != NULL) return -3;
  if (APerformanceHint_getPreferredUpdateRateNanos(NULL) > 0) return -4;
  if (APerformanceHint_updateTargetWorkDuration(NULL, 16666666) == 0 ||
      APerformanceHint_reportActualWorkDuration(NULL, 0) == 0)
    return -5;
  APerformanceHint_closeSession(NULL);
  return 33;
}
// A window's own function pointers, which Filament calls (Google Maps): Android's ANativeWindow
// has `query` 144 bytes in and `perform` 152. Returns 24, the operation Filament asks for (the next
// frame's number), or a negative number for the step that failed.
extern void* ANativeWindow_fromSurface(JNIEnv* env, jobject surface);
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_windowTest(JNIEnv* e, jclass c) {
  char* w = (char*)ANativeWindow_fromSurface(e, NULL);
  if (!w) return -1;
  if (*(int*)w != (('_' << 24) | ('w' << 16) | ('n' << 8) | 'd') || ((int*)w)[1] != 192) return -2;
  int (*query)(const void*, int, int*) = *(int (**)(const void*, int, int*))(w + 144);
  int (*perform)(void*, int, ...) = *(int (**)(void*, int, ...))(w + 152);
  if (!query || !perform) return -3;
  int format = 0;
  if (query(w, 2 /*NATIVE_WINDOW_FORMAT*/, &format) != 0 || format != 1) return -4;
  unsigned long long frame = 7;
  if (perform(w, 24 /*NATIVE_WINDOW_GET_NEXT_FRAME_ID*/, &frame) == 0 || frame != 7) return -5;
  return 24;
}
// acl's AConfiguration, as SDL2 reads the user's locale: a new one is empty, and one filled from
// the asset manager carries the host locale's language and country. Returns the four letters
// packed into an int (language, then country), or a negative number for the step that failed.
typedef struct AConfiguration AConfiguration;
extern AConfiguration* AConfiguration_new(void);
extern void AConfiguration_delete(AConfiguration* c);
extern void AConfiguration_fromAssetManager(AConfiguration* c, void* am);
extern void AConfiguration_getLanguage(AConfiguration* c, char* out);
extern void AConfiguration_getCountry(AConfiguration* c, char* out);
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_configTest(JNIEnv* e, jclass c) {
  AConfiguration* cfg = AConfiguration_new();
  if (!cfg) return -1;
  char lang[2] = {'?', '?'}, country[2] = {'?', '?'};
  AConfiguration_getLanguage(cfg, lang);
  AConfiguration_getCountry(cfg, country);
  if (lang[0] || lang[1] || country[0] || country[1]) return -2;
  AConfiguration_fromAssetManager(cfg, 0);
  AConfiguration_getLanguage(cfg, lang);
  AConfiguration_getCountry(cfg, country);
  AConfiguration_delete(cfg);
  return (jint)(((unsigned)(unsigned char)lang[0] << 24) | ((unsigned)(unsigned char)lang[1] << 16) |
                ((unsigned)(unsigned char)country[0] << 8) | (unsigned char)country[1]);
}
// One field of a filled AConfiguration by index, for acl-ndk-probe --config; -1 asks for the
// sum of every getter on a configuration that was never filled, which is 0.
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_configField(JNIEnv* e, jclass c, jint which) {
  AConfiguration* cfg = AConfiguration_new();
  if (!cfg) return -100;
  if (which >= 0) AConfiguration_fromAssetManager(cfg, 0);
  const int32_t v[] = {
    AConfiguration_getScreenWidthDp(cfg), AConfiguration_getScreenHeightDp(cfg),
    AConfiguration_getSmallestScreenWidthDp(cfg), AConfiguration_getDensity(cfg),
    AConfiguration_getOrientation(cfg), AConfiguration_getScreenSize(cfg),
    AConfiguration_getScreenLong(cfg), AConfiguration_getUiModeNight(cfg),
    AConfiguration_getLayoutDirection(cfg), AConfiguration_getSdkVersion(cfg),
    AConfiguration_getScreenRound(cfg), AConfiguration_getUiModeType(cfg),
    AConfiguration_getTouchscreen(cfg), AConfiguration_getKeyboard(cfg),
    AConfiguration_getKeysHidden(cfg), AConfiguration_getNavigation(cfg),
    AConfiguration_getNavHidden(cfg), AConfiguration_getMcc(cfg), AConfiguration_getMnc(cfg),
  };
  const int n = (int)(sizeof(v) / sizeof(v[0]));
  jint r = -101;
  if (which < 0) { r = 0; for (int i = 0; i < n; i++) r += v[i]; }
  else if (which < n) r = v[which];
  AConfiguration_delete(cfg);
  return r;
}
// Exercises the JNIEnv/JavaVM boundary: GetEnv (VM up-call) then GetVersion/FindClass/
// RegisterNatives (Env up-calls), each crossing bionic->glibc. Returns JNI_VERSION_1_6.
JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void* reserved) {
  JNIEnv* env = 0;
  if ((*vm)->GetEnv(vm, (void**)&env, JNI_VERSION_1_6) != JNI_OK) return -1;
  (void)(*env)->GetVersion(env);
  jclass c = (*env)->FindClass(env, "com/acl/ndktest/Main");
  JNINativeMethod m = { "answer", "()I", (void*)the_registered };
  if ((*env)->RegisterNatives(env, c, &m, 1) != JNI_OK) return -1;
  t_marker = 33;                              // bionic TLS after the up-calls returned
  return JNI_VERSION_1_6;
}
EOF

# Link against the real bionic libs by full path so NEEDED sonames are bionic (libc.so, not
# libc.so.6) and no glibc crt/loader leaks in. -nostdlib + explicit crt = a clean bionic .so.
# -fno-emulated-tls: use native ELF TLS (__tls_get_addr, provided by bionic) for __thread rather
# than clang's android-default emulated-TLS (__emutls_get_address, a compiler-rt symbol not in bionic).
"$CLANG" --target="${TRIPLE[@]}" \
  -fPIC -shared -nostdlib -fno-emulated-tls -Wl,-soname,libndktest.so \
  -I"$INC_JNI" -I"$INC_LOG" -I"$INC_SLES" \
  -o "$OUT/libndktest.so" \
  "$CRTBEGIN" "$OUT/ndktest.c" "$CRTEND" \
  "$BIONIC_LIBC" "$BIONIC_LIBLOG" "$BIONIC_LIBDL" $ACL_LIBANDROID \
  -fuse-ld=lld 2>/dev/null \
|| "$CLANG" --target="${TRIPLE[@]}" -fPIC -shared -nostdlib -fno-emulated-tls \
     -Wl,-soname,libndktest.so -I"$INC_JNI" -I"$INC_LOG" -I"$INC_SLES" -o "$OUT/libndktest.so" \
     "$CRTBEGIN" "$OUT/ndktest.c" "$CRTEND" \
     "$BIONIC_LIBC" "$BIONIC_LIBLOG" "$BIONIC_LIBDL" $ACL_LIBANDROID -fuse-ld=lld

# --- Two libraries with no natives of their own, which both link one that has ---
cat >"$OUT/dep.c" <<'EOF'
// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l fixture (generated). No GPL-3.0 sources.
#include <jni.h>
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_00024Linked_linkedAnswer(JNIEnv* e, jclass c) {
  (void)e; (void)c;
  return 88;
}
// @CriticalNative: no JNIEnv and no class. 1a + 2b ... + 9i, + 2x + 2y.
JNIEXPORT jlong JNICALL
Java_com_acl_ndktest_Main_00024Critical_byName(jlong a, jlong b, jlong c, jlong d, jlong e,
                                               jlong f, jlong g, jlong h, jlong i, jdouble x,
                                               jfloat y) {
  return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h + 9 * i + (jlong)(2 * x) +
         (jlong)(2 * y);
}
static jlong critical_registered(jlong a, jint b) {
  return a + 2 * b;
}
static jlong plain_registered(JNIEnv* env, jclass cls, jlong a, jint b) {
  return (*env)->GetVersion(env) > 0 && cls != 0 ? a + 2 * b : -1;
}
// How many of the two it bound, and itself.
JNIEXPORT jint JNICALL
Java_com_acl_ndktest_Main_00024Critical_registerCritical(JNIEnv* env, jclass cls) {
  const JNINativeMethod m[] = {{"registered", "(JI)J", (void*)critical_registered},
                               {"plain", "(JI)J", (void*)plain_registered}};
  return (*env)->RegisterNatives(env, cls, m, 2) == JNI_OK ? 3 : 0;
}
EOF
"$CLANG" --target="${TRIPLE[@]}" -fPIC -shared -nostdlib -fno-emulated-tls -I"$INC_JNI" \
  -Wl,-soname,libndkdep.so -o "$OUT/libndkdep.so" \
  "$CRTBEGIN" "$OUT/dep.c" "$CRTEND" "$BIONIC_LIBC" -fuse-ld=lld
for via in libndkvia1 libndkvia2; do
  "$CLANG" --target="${TRIPLE[@]}" -fPIC -shared -nostdlib -Wl,-soname,"$via.so" \
    -o "$OUT/$via.so" "$CRTBEGIN" "$CRTEND" "$OUT/libndkdep.so" "$BIONIC_LIBC" -fuse-ld=lld
done

# --- A library that takes its C++ runtime calls from libstdc++.so, as an old NDK's does ---
ACL_LIBSTDCXX="$(dirname "$ACL_LIBANDROID")/libstdc++.so"
if [ -f "$ACL_LIBSTDCXX" ]; then
  cat >"$OUT/cxxtest.c" <<'EOF'
// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l fixture (generated). No GPL-3.0 sources.
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

void* _Znwm(unsigned long);
void* _ZnamRKSt9nothrow_t(unsigned long, const void*);
void _ZdlPv(void*);
void _ZdaPv(void*);
int __cxa_guard_acquire(int64_t*);
void __cxa_guard_release(int64_t*);
void __cxa_guard_abort(int64_t*);
extern const char _ZSt7nothrow;

static int64_t guard;
static int made;
static int seen[8];

// What a compiler makes of a function's static object.
static void* use(void* arg) {
  if (__cxa_guard_acquire(&guard)) {
    usleep(50000);  // the others wait here
    made++;
    __cxa_guard_release(&guard);
  }
  seen[(long)arg] = made;
  return 0;
}

__attribute__((visibility("default"))) int
Java_com_acl_ndktest_Main_cxxTest(void* env, void* cls) {
  (void)env;
  (void)cls;
  char* a = _Znwm(24);
  char* b = _Znwm(0);
  char* c = _ZnamRKSt9nothrow_t(4096, &_ZSt7nothrow);
  if (a == 0 || b == 0 || c == 0 || a == b) return 1;
  memset(a, 1, 24);
  memset(c, 2, 4096);
  if (a[23] != 1 || c[0] != 2) return 2;
  _ZdlPv(a);
  _ZdlPv(b);
  _ZdaPv(c);
  // A constructor that failed: the next one tries again.
  if (__cxa_guard_acquire(&guard) != 1) return 3;
  __cxa_guard_abort(&guard);
  pthread_t t[8];
  for (long i = 0; i < 8; i++)
    if (pthread_create(&t[i], 0, use, (void*)i) != 0) return 4;
  for (int i = 0; i < 8; i++) pthread_join(t[i], 0);
  for (int i = 0; i < 8; i++)
    if (seen[i] != 1) return 5;
  if (*(char*)&guard == 0 || __cxa_guard_acquire(&guard) != 0) return 6;
  return 44;
}
EOF
  "$CLANG" --target="${TRIPLE[@]}" -fPIC -shared -nostdlib -fno-emulated-tls \
    -Wl,-soname,libcxxtest.so -o "$OUT/libcxxtest.so" \
    "$CRTBEGIN" "$OUT/cxxtest.c" "$CRTEND" "$ACL_LIBSTDCXX" "$BIONIC_LIBC" -fuse-ld=lld
fi

# --- A second .so that links a4l's libmediandk.so, where the stage has one ---
ACL_LIBMEDIANDK="$(dirname "$ACL_LIBANDROID")/libmediandk.so"
if [ -f "$ACL_LIBMEDIANDK" ]; then
  cat >"$OUT/mediatest.c" <<'EOF'
// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l fixture (generated); calls the NDK media API as
// <media/NdkMediaFormat.h> and <media/NdkMediaCodec.h> declare it. No GPL-3.0 sources.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef struct AMediaFormat AMediaFormat;
typedef struct AMediaCodec AMediaCodec;
extern const char* AMEDIAFORMAT_KEY_MIME;
extern const char* AMEDIAFORMAT_KEY_SAMPLE_RATE;
extern const char* AMEDIAFORMAT_KEY_CHANNEL_COUNT;
AMediaFormat* AMediaFormat_new(void);
int32_t AMediaFormat_delete(AMediaFormat*);
void AMediaFormat_setInt32(AMediaFormat*, const char*, int32_t);
void AMediaFormat_setString(AMediaFormat*, const char*, const char*);
void AMediaFormat_setBuffer(AMediaFormat*, const char*, const void*, size_t);
bool AMediaFormat_getInt32(AMediaFormat*, const char*, int32_t*);
bool AMediaFormat_getString(AMediaFormat*, const char*, const char**);
bool AMediaFormat_getBuffer(AMediaFormat*, const char*, void**, size_t*);
const char* AMediaFormat_toString(AMediaFormat*);
AMediaCodec* AMediaCodec_createDecoderByType(const char*);
int32_t AMediaCodec_start(AMediaCodec*);
int32_t AMediaCodec_releaseOutputBufferAtTime(AMediaCodec*, size_t, int64_t);
int32_t AMediaCodec_getName(AMediaCodec*, char**);
void AMediaCodec_releaseName(AMediaCodec*, char*);
bool AMediaCodecActionCode_isRecoverable(int32_t);
bool AMediaCodecActionCode_isTransient(int32_t);
typedef struct AMediaCodecCryptoInfo AMediaCodecCryptoInfo;
AMediaCodecCryptoInfo* AMediaCodecCryptoInfo_new(int, uint8_t key[16], uint8_t iv[16], int,
                                                 size_t*, size_t*);
int32_t AMediaCodecCryptoInfo_delete(AMediaCodecCryptoInfo*);
size_t AMediaCodecCryptoInfo_getNumSubSamples(AMediaCodecCryptoInfo*);
int32_t AMediaCodecCryptoInfo_getKey(AMediaCodecCryptoInfo*, uint8_t*);
int32_t AMediaCodecCryptoInfo_getIV(AMediaCodecCryptoInfo*, uint8_t*);
int AMediaCodecCryptoInfo_getMode(AMediaCodecCryptoInfo*);
int32_t AMediaCodecCryptoInfo_getClearBytes(AMediaCodecCryptoInfo*, size_t*);
int32_t AMediaCodecCryptoInfo_getEncryptedBytes(AMediaCodecCryptoInfo*, size_t*);
typedef struct AMediaExtractor AMediaExtractor;
AMediaExtractor* AMediaExtractor_new(void);
int32_t AMediaExtractor_delete(AMediaExtractor*);
int32_t AMediaExtractor_setDataSourceFd(AMediaExtractor*, int, int64_t, int64_t);
size_t AMediaExtractor_getTrackCount(AMediaExtractor*);
AMediaFormat* AMediaExtractor_getTrackFormat(AMediaExtractor*, size_t);
int32_t AMediaExtractor_selectTrack(AMediaExtractor*, size_t);
long AMediaExtractor_readSampleData(AMediaExtractor*, uint8_t*, size_t);
int64_t AMediaExtractor_getSampleTime(AMediaExtractor*);
bool AMediaExtractor_advance(AMediaExtractor*);
int32_t AMediaExtractor_seekTo(AMediaExtractor*, int64_t, int);
typedef struct AImageReader AImageReader;
int32_t AImageReader_newWithUsage(int32_t, int32_t, int32_t, uint64_t, int32_t, AImageReader**);
int32_t AImageReader_getWidth(const AImageReader*, int32_t*);
void AImageReader_delete(AImageReader*);

// 77 when every step holds; a negative number names the step that did not.
__attribute__((visibility("default")))
int Java_com_acl_ndktest_Main_mediaFormatTest(void* e, void* c) {
  (void)e; (void)c;
  if (strcmp(AMEDIAFORMAT_KEY_MIME, "mime") != 0 ||
      strcmp(AMEDIAFORMAT_KEY_SAMPLE_RATE, "sample-rate") != 0) return -1;
  AMediaFormat* f = AMediaFormat_new();
  if (!f) return -2;
  AMediaFormat_setString(f, AMEDIAFORMAT_KEY_MIME, "audio/mp4a-latm");
  AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_SAMPLE_RATE, 44100);
  AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_CHANNEL_COUNT, 2);
  const unsigned char csd[4] = {0x12, 0x10, 0x00, 0xff};
  AMediaFormat_setBuffer(f, "csd-0", csd, sizeof csd);
  const char* mime = NULL;
  int32_t rate = 0, channels = 0, none = 5;
  if (!AMediaFormat_getString(f, AMEDIAFORMAT_KEY_MIME, &mime) ||
      strcmp(mime, "audio/mp4a-latm") != 0) return -3;
  if (!AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_SAMPLE_RATE, &rate) || rate != 44100) return -4;
  if (!AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &channels) || channels != 2)
    return -5;
  // A key that is absent, and one of another type, are both "not there".
  if (AMediaFormat_getInt32(f, "absent", &none) || none != 5) return -6;
  if (AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_MIME, &none)) return -7;
  void* data = NULL;
  size_t size = 0;
  if (!AMediaFormat_getBuffer(f, "csd-0", &data, &size) || size != sizeof csd ||
      memcmp(data, csd, size) != 0 || data == (const void*)csd) return -8;
  // Setting a key again replaces its value and may change its type.
  AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_SAMPLE_RATE, 48000);
  if (!AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_SAMPLE_RATE, &rate) || rate != 48000) return -9;
  AMediaFormat_setString(f, "csd-0", "now a string");
  if (AMediaFormat_getBuffer(f, "csd-0", &data, &size)) return -10;
  const char* text = AMediaFormat_toString(f);
  if (!text || !strstr(text, "sample-rate: int32(48000)") ||
      !strstr(text, "mime: string(audio/mp4a-latm)")) return -11;
  if (AMediaFormat_delete(f) != 0) return -12;
  // No codec stands behind AMediaCodec yet: NULL, and a call on it is an error, not a crash.
  AMediaCodec* codec = AMediaCodec_createDecoderByType("audio/mp4a-latm");
  if (codec != NULL) return -13;
  if (AMediaCodec_start(codec) == 0) return -14;
  // The rest of the codec's calls are there to be imported, and say the same.
  if (AMediaCodec_releaseOutputBufferAtTime(codec, 0, 0) == 0) return -15;
  char* name = (char*)mime;
  if (AMediaCodec_getName(codec, &name) == 0 || name != NULL) return -16;
  AMediaCodec_releaseName(codec, name);
  if (!AMediaCodecActionCode_isTransient(1) || AMediaCodecActionCode_isTransient(2) ||
      !AMediaCodecActionCode_isRecoverable(2) || AMediaCodecActionCode_isRecoverable(0))
    return -17;
  // AMediaCodecCryptoInfo keeps what it is given, as its own copy.
  uint8_t key[16], iv[16], got[16];
  for (int i = 0; i < 16; i++) { key[i] = (uint8_t)(i + 1); iv[i] = (uint8_t)(0xf0 + i); }
  size_t clear[2] = {4, 8}, encrypted[2] = {16, 32}, sizes[2] = {0, 0};
  AMediaCodecCryptoInfo* info = AMediaCodecCryptoInfo_new(2, key, iv, 1, clear, encrypted);
  if (!info) return -18;
  clear[0] = 99;
  if (AMediaCodecCryptoInfo_getNumSubSamples(info) != 2 ||
      AMediaCodecCryptoInfo_getMode(info) != 1) return -19;
  if (AMediaCodecCryptoInfo_getKey(info, got) != 0 || memcmp(got, key, 16) != 0) return -20;
  if (AMediaCodecCryptoInfo_getIV(info, got) != 0 || memcmp(got, iv, 16) != 0) return -21;
  if (AMediaCodecCryptoInfo_getClearBytes(info, sizes) != 0 || sizes[0] != 4 || sizes[1] != 8)
    return -22;
  if (AMediaCodecCryptoInfo_getEncryptedBytes(info, sizes) != 0 || sizes[0] != 16 ||
      sizes[1] != 32) return -23;
  if (AMediaCodecCryptoInfo_delete(info) != 0) return -24;
  // An extractor is made but reads no container yet: unsupported, no tracks, no samples.
  AMediaExtractor* x = AMediaExtractor_new();
  if (!x) return -25;
  if (AMediaExtractor_setDataSourceFd(x, 0, 0, 0) != -10002) return -26;
  if (AMediaExtractor_getTrackCount(x) != 0 || AMediaExtractor_getTrackFormat(x, 0) != NULL)
    return -27;
  if (AMediaExtractor_selectTrack(x, 0) == 0 || AMediaExtractor_readSampleData(x, got, 16) >= 0 ||
      AMediaExtractor_getSampleTime(x) != -1 || AMediaExtractor_advance(x) ||
      AMediaExtractor_seekTo(x, 0, 0) == 0) return -28;
  if (AMediaExtractor_delete(x) != 0) return -29;
  // An image reader is the runtime's buffer queue. This probe has no runtime: a reader cannot
  // be made, and says so. Bad arguments are refused before that.
  AImageReader* r = (AImageReader*)&got;
  if (AImageReader_newWithUsage(0, 1, 0x23, 0x100, 1, &r) != -10004 || r != NULL) return -30;
  if (AImageReader_newWithUsage(1, 1, 0x23, 0x100, 1, NULL) != -10004) return -31;
  r = (AImageReader*)&got;
  if (AImageReader_newWithUsage(1, 1, 0x23, 0x100, 1, &r) != -10000 || r != NULL) return -32;
  int32_t rw = 0;
  if (AImageReader_getWidth(NULL, &rw) != -10004) return -33;
  AImageReader_delete(NULL);
  return 77;
}
EOF
  "$CLANG" --target="${TRIPLE[@]}" -fPIC -shared -nostdlib -fno-emulated-tls \
    -Wl,-soname,libmediatest.so -o "$OUT/libmediatest.so" \
    "$CRTBEGIN" "$OUT/mediatest.c" "$CRTEND" "$BIONIC_LIBC" "$ACL_LIBMEDIANDK" -fuse-ld=lld
  echo "== built $OUT/libmediatest.so =="
fi

echo "== built $OUT/libndktest.so =="
readelf -d "$OUT/libndktest.so" | grep -E 'NEEDED|SONAME'
echo "== exported symbol =="
readelf -sW "$OUT/libndktest.so" | grep nativeAnswer | head -1

# The rest runs the library on this machine.
[ "${ACL_BIONIC_ARCH:-x86_64}" = "arm64" ] && [ "$(uname -m)" != "aarch64" ] && exit 0

# --- A glibc probe that tries to dlopen it (the failure) ---
cat >"$OUT/dltest.c" <<'EOF'
// SPDX-License-Identifier: Apache-2.0
// Provenance: original acl spike fixture (generated). No GPL-3.0 sources.
#include <dlfcn.h>
#include <stdio.h>
int main(int argc, char** argv) {
  void* h = dlopen(argv[1], RTLD_NOW);
  if (!h) { printf("dlopen FAILED: %s\n", dlerror()); return 1; }
  int (*fn)(void*, void*) = (int(*)(void*,void*))dlsym(h, "Java_com_acl_ndktest_Main_nativeAnswer");
  printf("loaded; nativeAnswer=%d\n", fn ? fn(0,0) : -1);
  return 0;
}
EOF
cc -o "$OUT/dltest" "$OUT/dltest.c" -ldl   # host glibc cc

echo "== glibc dlopen of the bionic .so =="
"$OUT/dltest" "$OUT/libndktest.so" || true
echo "(expected: 'dlopen FAILED: .../libc.so: invalid ELF header' — the host NDK loader gap)"
echo "artifacts in $OUT"
