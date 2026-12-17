// SPDX-License-Identifier: Apache-2.0
// Provenance: original test fixture; Android SDK docs (android.app.Activity
// lifecycle, System.loadLibrary) + the JNI spec (RegisterNatives). No GPL-3.0 sources.
//
// The app half of the bionic-NDK end-to-end (ADR-5 / R-6, docs/ndk-scope.md): a real
// Activity whose native method is implemented by a *bionic-ABI* lib/x86_64/libndktest.so
// (built by tools/build-ndk-repro.sh). On host ART, System.loadLibrary -> Runtime.nativeLoad
// is routed by a4l's gated hook (jvm_vm register_ndk_loadlibrary_override) into the
// in-process bionic linker, which drives the .so's JNI_OnLoad across the two-libc %fs
// boundary; JNI_OnLoad FindClass'es THIS class and RegisterNatives-binds answer().
//
// Both ways a native can bind are exercised here:
//   answer()        RegisterNatives'd by the .so's JNI_OnLoad — the .so hands a4l the pointer.
//   nativeAnswer()  bound by NAME: the .so exports Java_com_acl_ndktest_Main_nativeAnswer and
//                   nothing registers it. ART binds such a native by dlsym'ing that symbol on a
//                   handle *it* dlopen'ed; the lib lives in the bionic linker's namespace, so ART
//                   has no handle and the lookup can never succeed. a4l resolves the name itself
//                   at load time and hands ART a trampoline (src/ndk/native_bind.h).
//
// The native answer() up-calls helper(20, 30) (a varargs CallStaticIntMethod back across the
// boundary into ART) and returns 4200 + 50 = 4250 — so the printed value proves the whole
// round trip ran, not merely that the library loaded. nativeAnswer() returns a flat 42.
package com.acl.ndktest;

import android.app.Activity;
import android.os.Bundle;
import android.system.ErrnoException;
import android.system.Os;
import android.util.Log;

import dalvik.annotation.optimization.CriticalNative;

public class Main extends Activity {
    static {
        // Set through Java before the library loads, as Qt's loader passes its plugin
        // paths: native code must see the first and not the second.
        try {
            Os.setenv("ACL_NDK_ENV_EARLY", "early", true);
            Os.setenv("ACL_NDK_ENV_GONE", "gone", true);
            Os.unsetenv("ACL_NDK_ENV_GONE");
        } catch (ErrnoException e) {
            Log.e("acl", "ENV: setenv failed: " + e);
        }
        load("ndktest");   // -> Runtime.nativeLoad -> a4l's bionic loader
    }

    // Opt-in (run_ndk_art_test.py --in-apk): straight from the APK, where the library lies
    // stored on a page, as an app with extractNativeLibs="false" has its libraries loaded.
    private static void load(String name) {
        final String dir = System.getenv("ACL_NDK_TEST_IN_APK");
        if (dir == null) {
            System.loadLibrary(name);
        } else {
            System.load(dir + "/lib" + name + ".so");
        }
    }

    // Bound by the bionic .so's JNI_OnLoad via RegisterNatives.
    public static native int answer();

    // Bound by NAME: the .so exports Java_com_acl_ndktest_Main_nativeAnswer, nothing registers it.
    public static native int nativeAnswer();

    // Bound by NAME in a nested class, which the library is not loaded from: the .so exports
    // Java_com_acl_ndktest_Main_00024Nested_nestedAnswer ($ is _00024 in a JNI name). a4l found
    // no class for such a name and left the native unbound, as Microsoft's telemetry SDK in
    // Teams declares its natives in LogManagerProvider$LogManagerImpl.
    static final class Nested {
        static native int nestedAnswer();
    }

    // Bound by NAME from a library the one loaded depends on: libndkvia1.so and libndkvia2.so
    // have no natives, and both link libndkdep.so, which exports this one. Google Maps loads
    // such a library, and all its natives are in the one it links.
    static final class Linked {
        static native int linkedAnswer();
    }

    // ART calls a @CriticalNative with its arguments alone: no JNIEnv, no class. One is bound by
    // name, the other by registerCritical(); both return a + 2b + 3c ... of what they were given,
    // some of it on the stack. a4l put a JNIEnv over the first argument, and Google Maps' protobuf
    // library read that as a pointer of its own.
    static final class Critical {
        @CriticalNative static native long byName(long a, long b, long c, long d, long e, long f,
                                                  long g, long h, long i, double x, float y);
        @CriticalNative static native long registered(long a, int b);
        static native long plain(long a, int b);
        static native int registerCritical();

        static String check() {
            int bound = registerCritical();
            boolean ok = true;
            for (int i = 0; i < 20000; i++) {  // long enough for the JIT's own call as well
                ok &= byName(1L << 40, 2, 3, 4, 5, 6, 7, 8, 9, 0.5, 2.0f) == (1L << 40) + 284 + 5
                        && registered(i, 7) == i + 14 && plain(i, 7) == i + 14;
            }
            return "bound=" + bound + " arguments=" + ok;
        }
    }

    // Bound by name. Two native threads, one after the other, attach to the VM, call
    // callBack() and detach; see Java_com_acl_ndktest_Main_donorReuse in
    // tools/build-ndk-repro.sh.
    public static native int donorReuse();
    // Bound by name. One field of a filled AConfiguration; the order is configField's in
    // tools/build-ndk-repro.sh.
    public static native int configField(int which);
    // A native thread that detaches twice: the second is JNI_ERR (-1).
    public static native int detachTwice();

    // Bound by name. One native thread attaches to the VM, calls callBack() and detaches,
    // 400 times; see Java_com_acl_ndktest_Main_attachCycles in tools/build-ndk-repro.sh.
    public static native int attachCycles();

    // Called by each of donorReuse()'s threads: a native call down from Java on that thread.
    public static int callBack() {
        return answer();
    }

    // Bound by name. Installs a SIGSEGV handler and reports whether a4l's was put back; see
    // Java_com_acl_ndktest_Main_handlerKept in tools/build-ndk-repro.sh.
    public static native int handlerKept();

    // Bound by name. The UTC offset of local time now, in seconds, as native code reads its
    // clock (bionic's localtime_r).
    public static native int localOffset();

    // Bound by name. ro.build.version.sdk as the library's native code reads it; see
    // Java_com_acl_ndktest_Main_sdkProperty in tools/build-ndk-repro.sh.
    public static native int sdkProperty();
    // Bound by name. What native code sees of the variables Java set through Os.setenv; see
    // Java_com_acl_ndktest_Main_envSeen in tools/build-ndk-repro.sh.
    public static native int envSeen();

    // Bound by name. An AAudio output with a data callback, run for 300 ms; see
    // Java_com_acl_ndktest_Main_aaudioPlay in tools/build-ndk-repro.sh.
    public static native int aaudioPlay();

    // Bound by name. Eight threads calling RegisterNatives at once; see
    // Java_com_acl_ndktest_Main_registerStorm in tools/build-ndk-repro.sh. stormTarget is
    // what they register.
    public static native int registerStorm();
    public static native int stormTarget();

    // Bound by name. Watches the functions native code calls Java through; see
    // Java_com_acl_ndktest_Main_watchTables in tools/build-ndk-repro.sh.
    public static native int watchTables(boolean on);

    // Bound by name. An OpenSL ES recorder with a buffer queue, run for 300 ms; see
    // Java_com_acl_ndktest_Main_openslesRecord in tools/build-ndk-repro.sh.
    public static native int openslesRecord();

    // Bound by name. An OpenSL ES player with a buffer queue, run for 400 ms with a pause; see
    // Java_com_acl_ndktest_Main_openslesPlay in tools/build-ndk-repro.sh.
    public static native int openslesPlay();

    // A null dereference, which ART finds by the fault it raises: the handler that turns the
    // fault into the exception has to know the thread is ART's.
    static Object sNothing;
    static String nullCheck() {
        try {
            return sNothing.toString();
        } catch (NullPointerException e) {
            return "caught";
        }
    }

    // Up-called BY the native, from bionic %fs back into ART's glibc %fs.
    public static int helper(int a, int b) {
        return a + b;
    }

    // What a trace of this method prints: a String, a long, and an argument named by kind.
    String traced(String name, long big, int[] more) {
        return name + big + more.length;
    }

    // --tz: the host's zone changes while the app runs. The test's /etc/localtime stand-in
    // (ACL_TZ_LOCALTIME_PATH) is linked to Asia/Kolkata (+5:30), as timedatectl does it, and
    // native code is to see the new offset without a restart: it kept the one it started with.
    private static void timeZoneChange() {
        final String path = System.getenv("ACL_TZ_LOCALTIME_PATH");
        try {
            if (path == null) throw new IllegalStateException("no ACL_TZ_LOCALTIME_PATH");
            final String fresh = path + ".new";
            new java.io.File(fresh).delete();
            android.system.Os.symlink("/usr/share/zoneinfo/Asia/Kolkata", fresh);
            android.system.Os.rename(fresh, path);
        } catch (Exception e) {
            Log.i("acl", "TZ: change not made: " + e);
            return;
        }
        int offset = localOffset();
        for (int i = 0; i < 100 && offset == 32400; i++) {  // up to 10 s
            try {
                Thread.sleep(100);
            } catch (InterruptedException e) {
                break;
            }
            offset = localOffset();
        }
        Log.i("acl", "TZ: native offset after the change=" + offset);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        Log.i("acl", "Main.onCreate: bionic native answer()=" + answer()
                     + " nativeAnswer()=" + nativeAnswer());

        load("ndkvia1");
        load("ndkvia2");
        Log.i("acl", "LINKED: Main$Linked.linkedAnswer()=" + Linked.linkedAnswer());

        Log.i("acl", "CRITICAL: " + Critical.check());

        Log.i("acl", "PROPS: native ro.build.version.sdk=" + sdkProperty());

        // Set after the library loaded, and one that must not overwrite the early one.
        try {
            Os.setenv("ACL_NDK_ENV_LATE", "late", true);
            Os.setenv("ACL_NDK_ENV_EARLY", "replaced", false);
        } catch (ErrnoException e) {
            Log.e("acl", "ENV: setenv failed: " + e);
        }
        Log.i("acl", "ENV: native sees " + envSeen());

        String nested;
        try {
            nested = String.valueOf(Nested.nestedAnswer());
        } catch (UnsatisfiedLinkError e) {
            nested = "unbound";
        }
        Log.i("acl", "NESTED: Main$Nested.nestedAnswer()=" + nested);

        // Opt-in (run_ndk_art_test.py --donor): a native thread that attaches after another
        // has detached, and takes a native call from Java.
        // Opt-in (run_ndk_art_test.py --tz): the clock as native code sees it.
        if (System.getenv("ACL_NDK_TEST_TZ") != null) {
            Log.i("acl", "TZ: native offset=" + localOffset());
            timeZoneChange();
        }
        if (System.getenv("ACL_NDK_TEST_DONOR") != null) {
            Log.i("acl", "DONOR: second attached thread got " + donorReuse());
            Log.i("acl", "DONOR: a second detach answered " + detachTwice());
            // Native code is told the display a4l advertises: the screen in dp, the
            // density and the orientation, with the SDK version. The test sets
            // ACL_DISPLAY_SIZE and ACL_DENSITY_DPI.
            Log.i("acl", "DONOR: AConfiguration " + configField(0) + "x" + configField(1)
                    + "dp density " + configField(3) + " orientation " + configField(4)
                    + " size " + configField(5) + " sdk " + configField(9));
        }

        // Opt-in (run_ndk_art_test.py --cycles): one native thread attaches and detaches
        // over and over, as a library's callback thread does.
        if (System.getenv("ACL_NDK_TEST_CYCLES") != null) {
            Log.i("acl", "CYCLES: one native thread attached and detached " + attachCycles()
                         + " times");
        }

        // Opt-in (run_ndk_art_test.py --storm): threads register natives all at once.
        if (System.getenv("ACL_NDK_TEST_STORM") != null) {
            final int made = registerStorm();
            Log.i("acl", "STORM: registered=" + made + " target=" + stormTarget());
            // Each load goes to a4l's loader, also of a library that is there already.
            final int began = watchTables(true);
            for (int i = 0; i < 200; i++) System.loadLibrary("ndktest");
            Log.i("acl", "STORM: watch=" + began + " changed=" + watchTables(false));
        }

        // Opt-in (run_ndk_art_test.py --aaudio): the library plays through libaaudio.so.
        if (System.getenv("ACL_NDK_TEST_AAUDIO") != null) {
            final int calls = aaudioPlay();
            Log.i("acl", "AAUDIO: result=" + calls + " fed=" + (calls >= 2));
        }

        // Opt-in (run_ndk_art_test.py --opensles): the library records and plays through
        // libOpenSLES.so.
        // 300 ms in 20 ms buffers is 15 callbacks.
        if (System.getenv("ACL_NDK_TEST_OPENSLES") != null) {
            final int calls = openslesRecord();
            Log.i("acl", "OPENSLES: result=" + calls + " paced=" + (calls >= 10 && calls <= 17));
            // 400 ms in 10 ms buffers is 40 callbacks. The output also takes its own
            // buffer's worth ahead at each of the two starts, 80 ms or so each.
            final int played = openslesPlay();
            Log.i("acl", "OPENSLES: played=" + played + " in time=" + (played >= 30 && played <= 70));
        }

        // Opt-in (run_ndk_art_test.py --handler): the library installs a fault handler of its
        // own, as a crash reporter does.
        if (System.getenv("ACL_NDK_TEST_HANDLER") != null) {
            Log.i("acl", "HANDLER: a4l's fault handler back=" + handlerKept());
        }

        // Opt-in (run_ndk_art_test.py --trace): a static method and an instance method the
        // test has named in ACL_JVMTI_TRACE, called with arguments it looks for in the trace.
        if (System.getenv("ACL_NDK_TEST_TRACE") != null) {
            Log.i("acl", "TRACE: called " + helper(40, 2) + " "
                         + traced("a4l", 7000000000L, new int[3]));
        }

        // Opt-in (run_ndk_art_test.py --nullcheck): with the library loaded, a null dereference
        // is a NullPointerException on the main thread, on a thread that has called a native
        // and on one that has not.
        if (System.getenv("ACL_NDK_TEST_NULLCHECK") != null) {
            final String[] seen = new String[2];
            final Thread[] threads = {
                new Thread(new Runnable() {
                    public void run() {
                        nativeAnswer();
                        seen[0] = nullCheck();
                    }
                }),
                new Thread(new Runnable() {
                    public void run() {
                        seen[1] = nullCheck();
                    }
                }),
            };
            for (Thread t : threads) {
                t.start();
                try {
                    t.join();
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                }
            }
            Log.i("acl", "NULLCHECK: main=" + nullCheck() + " after a native=" + seen[0]
                         + " plain=" + seen[1]);
        }

        // Opt-in (run_ndk_thread_test.py): call the same native from a NON-main thread. Only the
        // thread that bootstrapped the bionic linker has a bionic TCB, so a4l must refuse this
        // loudly. Left out of the default run because the refusal aborts the process by design.
        if (System.getenv("ACL_NDK_TEST_WORKER") != null) {
            Thread t = new Thread(new Runnable() {
                public void run() {
                    Log.i("acl", "WORKER: calling nativeAnswer() off the main thread");
                    Log.i("acl", "WORKER: nativeAnswer()=" + nativeAnswer());
                }
            });
            t.start();
            try {
                t.join();
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }
    }
}
