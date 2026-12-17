# SPDX-License-Identifier: Apache-2.0
# Provenance: original test harness; plan.md §5 (Tier B), docs/ndk-scope.md (ADR-5 / R-6);
# AOSP d8/zipalign host tooling. No GPL-3.0 sources.
#
# The bionic-NDK end-to-end on REAL host ART: an app's *bionic-ABI* native library, shipped in
# the APK as lib/x86_64/libndktest.so, is loaded in-process by a4l's bionic loader and its JNI
# round-trips back into ART — driven the way a real app does it (System.loadLibrary from an
# Activity), not by the acl-ndk-probe harness.
#
# The chain under test:
#   a4l run ndk.apk --vm=art
#     -> pkg extracts lib/x86_64/*.so -> $XDG_CACHE_HOME/a4l/<pkg>/lib, exports ACL_BIONIC_APP_LIBS
#     -> ART boots; ACL_BIONIC_LINKER set => Runtime.nativeLoad is routed to a4l (jvm_vm)
#     -> Main.<clinit> System.loadLibrary("ndktest") -> nativeLoad -> is_bionic_elf => true
#     -> in-process bionic linker dlopens it, JNI_OnLoad runs across the %fs boundary,
#        RegisterNatives binds answer()
#     -> a4l binds the loading class's remaining natives BY NAME (ART can't: it has no handle on
#        a lib the bionic linker opened), skipping what JNI_OnLoad already registered
#     -> Main.onCreate calls answer() -> down-call trampoline -> bionic native
#        -> helper(20,30) varargs up-call into ART -> 4250
# So the asserted 4250 proves load + JNI_OnLoad + down-call + up-call, not just a load; and
# nativeAnswer()=42 proves the bind-by-name path. answer()=4250 (not 9999) additionally proves a
# JNI_OnLoad registration beats the .so's exported Java_..._answer decoy — see build-ndk-repro.sh.
#
# Needs a host ART build ($ACL_ART_HOME), the AOSP host toolchain (d8/zipalign/jdk) and a built
# bionic ($AOSP, for the linker/sysroot/stub + the target .so). SKIPs (exit 77) when any is
# absent, so CI stays green without them.
#
# Usage: run_ndk_art_test.py <a4l> <source_root> <android.jar> <ndk.apk>
import glob
import os
import shutil
import subprocess
import sys
import tempfile

from ndk_probe_arch import probe_arch

SKIP = 77  # meson interprets exit 77 as "skipped"

# --worker mode: the fixture also calls the native from a NON-main thread — an ART thread bionic
# never created and knows nothing about. The trampoline attaches it on first use (a hand-built
# bionic TCB), so the native must simply WORK there, and the process must survive.
#
# What this really pins is the absence of the corruption this path used to cause. Before the
# per-thread work, the worker's native returned 42 quite happily and ART then died inside the GC —
# "Check failed: self == thread" — because the thread came back with the MAIN thread's glibc %fs,
# so Thread::Current() (a TLS read) named the wrong thread. So: the value must be right, the
# process must exit cleanly, and that GC check must never appear.
WORKER_CHECKS = [
    "attached thread",                 # the trampoline attached it lazily, on first use
    "WORKER: calling nativeAnswer() off the main thread",
    "WORKER: nativeAnswer()=42",       # the native ran correctly on its own TCB
]
WORKER_MUST_NOT = [
    "Check failed: self == thread",  # the ART corruption a shared/borrowed TCB used to cause
    "no bionic TCB",                 # nothing should be refused now
]

# --tz: a4l run on a host whose zone is Asia/Tokyo (no daylight saving, so a fixed +9 h), from
# a link in place of /etc/localtime, with TZ unset. The app's native code reads its clock
# through bionic, which a4l gave no TZ: localtime was GMT and an app's clock read UTC. The
# fixture then links the zone to Asia/Kolkata (+5:30), and native code is to follow. The x86
# bionic a4l stages (the device build) opens only the fixed
# /apex/com.android.tzdata/etc/tz/tzdata, so the run is in a sandbox that binds the ART home's
# tzdata there, as run-apk.sh's does. The fixture runs without a4l's HostBootstrap, so its
# Java default zone is libcore's own (GMT here): app-service checks Java's.
TZ_CHECKS = [
    "TZ: native offset=32400",
    "TZ: native offset after the change=19800",
]

# --donor: a native thread attaches to the VM after another has detached, so it is given the
# donor the first one had, and takes a native call from Java. 4250 is answer()'s round trip.
DONOR_CHECKS = [
    "DONOR: second attached thread got 4250",
    "DONOR: a second detach answered -1",
    "DONOR: AConfiguration 800x480dp density 240 orientation 2 size 3 sdk 33",
]

# --handler: the library installs a SIGSEGV handler of its own, as a crash reporter does, and
# 300 ms later a4l's is in place again.
HANDLER_CHECKS = [
    "shim-keeper armed",
    "HANDLER: a4l's fault handler back=1",
]

# --nullcheck: with the library loaded, so with a4l's handler over ART's fault handler, a null
# dereference in Java is still a NullPointerException: on the main thread, on a thread that
# has called a native, and on one that has not. On arm64 a4l took every such thread for one
# ART does not own, and the process died of SIGSEGV.
# --cycles: one native thread attaches to the VM, calls into Java and detaches, 400 times.
# ART keeps a page of an attached thread's stack protected after the detach; shown a stack
# that began above that page the next time, the thread lost a page an attach and ART refused
# it as too small after about 250 of them.
CYCLES_CHECKS = [
    "CYCLES: one native thread attached and detached 400 times",
]
CYCLES_MUST_NOT = [
    "too-small stack",
]

NULLCHECK_CHECKS = [
    "signal fs-shim installed",
    "NULLCHECK: main=caught after a native=caught plain=caught",
]

# --trace: ACL_JVMTI_TRACE names a static method and an instance method of the fixture. Each
# entry is logged with the method's arguments: integers and longs by value, a String in
# quotes, an array by kind. The static method's first argument is in the frame's first
# argument slot; the instance method's follows `this`. Needs ART's JVMTI plugin.
TRACE_CHECKS = [
    "JVMTI-TRACE: entered Lcom/acl/ndktest/Main;.helper(40, 2)",
    'JVMTI-TRACE: entered Lcom/acl/ndktest/Main;.traced("a4l", 7000000000, array)',
    "TRACE: called 42 a4l70000000003",
]

# --aaudio: the library opens libaaudio.so and plays a silent stream through a data callback.
AAUDIO_CHECKS = [
    "acl.audio.ndk: output: 48000 Hz, 2 ch",
    "fed=true",
]

# --opensles: the library opens libOpenSLES.so, records through a buffer queue and plays
# through one.
OPENSLES_CHECKS = [
    "acl.audio.ndk: input: 16000 Hz, 1 ch",
    "paced=true",
    "acl.audio.ndk: output: 48000 Hz, 2 ch",
    "in time=true",
]

# --storm: eight threads call RegisterNatives 500 times each, and the last binding works. Then
# a thread watches JNI's function tables while the library is loaded 200 times.
STORM_CHECKS = [
    "STORM: registered=4000 target=7",
    "STORM: watch=0 changed=0",
]

CHECKS = [
    "NDK bionic loader armed",   # the gated nativeLoad hook installed (bootstraps lazily)
    "loaded bionic native lib",   # routed as bionic (not glibc dlopen)
    # bind-by-name resolved the exported symbol ART could never have dlsym'd itself
    "bind-by-name: com.acl.ndktest.Main.nativeAnswer()I",
    # answer()=4250: load+OnLoad+down-call+up-call all ran (RegisterNatives path)
    # nativeAnswer()=42: the name-bound native ran (bind-by-name path)
    "Main.onCreate: bionic native answer()=4250 nativeAnswer()=42",
    # native code reads the system properties a4l reports, not libc's empty ones
    "PROPS: native ro.build.version.sdk=33",
    # Os.setenv reaches bionic's environment, before and after the load.
    "ENV: native sees 7",
    # a native of a nested class, bound by its exported name (Main$Nested is _00024Nested)
    "NESTED: Main$Nested.nestedAnswer()=77",
    # a native exported by a library that the loaded ones depend on
    "LINKED: Main$Linked.linkedAnswer()=88",
    # @CriticalNative methods get their own arguments, with no JNIEnv put over the first
    "CRITICAL: bound=3 arguments=true",
]


def first_executable(*paths):
    for pat in paths:
        for p in sorted(glob.glob(pat)):
            if os.access(p, os.X_OK):
                return p
    return None


def main() -> int:
    argv = list(sys.argv[1:])
    worker = "--worker" in argv           # off-main-thread refusal mode; see WORKER_CHECKS
    if worker:
        argv.remove("--worker")
    donor = "--donor" in argv             # attach-after-detach mode; see DONOR_CHECKS
    if donor:
        argv.remove("--donor")
    cycles = "--cycles" in argv           # attach and detach over and over; see CYCLES_CHECKS
    if cycles:
        argv.remove("--cycles")
    storm = "--storm" in argv             # concurrent RegisterNatives; see STORM_CHECKS
    if storm:
        argv.remove("--storm")
    handler = "--handler" in argv         # fault-handler keeper mode; see HANDLER_CHECKS
    if handler:
        argv.remove("--handler")
    nullcheck = "--nullcheck" in argv     # Java null checks under a4l's handler
    if nullcheck:
        argv.remove("--nullcheck")
    trace = "--trace" in argv             # a method trace with arguments; see TRACE_CHECKS
    if trace:
        argv.remove("--trace")
    aaudio = "--aaudio" in argv           # libaaudio.so output; see AAUDIO_CHECKS
    if aaudio:
        argv.remove("--aaudio")
    opensles = "--opensles" in argv       # libOpenSLES.so; see OPENSLES_CHECKS
    if opensles:
        argv.remove("--opensles")
    tz = "--tz" in argv                   # the app's clock in a set zone; see TZ_CHECKS
    if tz:
        argv.remove("--tz")
    # The library in an app bundle's ABI split, as Android installs a bundle: base.apk has no
    # lib/, split_config.<abi>.apk has it, and a4l is given the split in ACL_SPLIT_APKS. a4l read
    # the libraries from the APK it runs only, and a bundle's had to be merged into the base.
    split = "--split" in argv
    if split:
        argv.remove("--split")
    # The libraries loaded by path from inside the APK ("<apk>!/lib/<abi>/libx.so"). a4l took the
    # path for a file's and answered that there was none.
    in_apk = "--in-apk" in argv
    if in_apk:
        argv.remove("--in-apk")
    if len(argv) != 4:
        sys.stderr.write(
            "usage: run_ndk_art_test.py <acl> <src_root> <android.jar> <ndk.apk> "
            "[--worker|--donor|--cycles|--storm|--handler|--nullcheck|--trace|--aaudio|"
            "--opensles|--tz|--split|--in-apk]\n")
        return 2
    acl, src_root, android_jar, ndk_apk = argv

    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        sys.stdout.write("SKIP: ACL_ART_HOME not set (host ART build required)\n")
        return SKIP
    if not android_jar or not os.path.isfile(android_jar):
        sys.stdout.write("SKIP: no staged android.jar (framework stub layer)\n")
        return SKIP

    # AOSP tree root is three levels above out/host/linux-x86; $AOSP may point elsewhere.
    root = os.path.abspath(os.environ.get("ACL_AOSP_ROOT", os.path.join(home, "..", "..", "..")))
    d8 = os.path.join(home, "bin", "d8")
    # linux*-x86 only — prebuilts/build-tools also ships darwin-x86 (sorts first).
    zipalign = first_executable(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first_executable(
        os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
        os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("d8", d8), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            sys.stdout.write(f"SKIP: {name} not found under {root}\n")
            return SKIP

    # The a4l binary picks the architecture. An arm64 one runs under qemu-user here, on the
    # glibc arm64 ART tree named by ACL_ART_HOME_ARM64 (tools/assemble-arm64-art.sh); the dex
    # tools above are still the build machine's.
    arch, wrapper, why = probe_arch(acl, root)
    if arch is None:
        sys.stdout.write(f"SKIP: {why}\n")
        return SKIP
    abi = {"x86_64": "x86_64", "arm64": "arm64-v8a"}[arch]
    target_home = home
    if arch == "arm64":
        target_home = os.environ.get("ACL_ART_HOME_ARM64", "")
        if not os.path.isdir(target_home):
            sys.stdout.write("SKIP: ACL_ART_HOME_ARM64 not set (arm64 ART tree required)\n")
            return SKIP

    def run(cmd, env=None, cwd=None):
        subprocess.run(cmd, check=True, capture_output=True, text=True, env=env, cwd=cwd)

    work = tempfile.mkdtemp(prefix="acl-art-ndk-")
    try:
        tools = os.path.join(src_root, "tools")
        tool_env = dict(os.environ, ACL_AOSP_ROOT=root, ACL_BIONIC_ARCH=arch)
        # 1. the bionic runtime a4l bootstraps (linker64 + sysroot + stub), and the app's
        #    bionic-ABI .so. Both need a built bionic in $AOSP -> SKIP, not FAIL, if missing.
        stage = os.path.join(work, "bionic-runtime")
        so_dir = os.path.join(work, "repro")
        try:
            run([os.path.join(tools, "stage-bionic-runtime.sh"), stage], env=tool_env)
            # The fixture links a4l's libandroid.so, so build it against the runtime just staged.
            run([os.path.join(tools, "build-ndk-repro.sh"), so_dir],
                env=dict(tool_env, ACL_BIONIC_SYSROOT=os.path.join(stage, "bionic")))
        except subprocess.CalledProcessError as e:
            sys.stdout.write(f"SKIP: no built bionic in {root} ({os.path.basename(e.cmd[0])})\n")
            return SKIP

        # 2. framework shim dex + android.jar stub dex (a4l's build compiles the shims with the
        #    host javac, whose class-file version android-13's d8 rejects -> recompile at
        #    --release 8). Same recipe as run_activity_art_test.py.
        shim_srcs = (glob.glob(os.path.join(src_root, "framework/shim/**/*.java"), recursive=True)
                     + glob.glob(os.path.join(src_root, "third_party/aosp/frameworks/**/*.java"),
                                 recursive=True))
        shim_cls = os.path.join(work, "shimclasses")
        os.makedirs(shim_cls)
        run([javac, "--release", "8", "-cp", android_jar, "-d", shim_cls] + shim_srcs)
        shim_dex = os.path.join(work, "shim")
        os.makedirs(shim_dex)
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", shim_dex]
            + glob.glob(os.path.join(shim_cls, "**/*.class"), recursive=True))
        stub_dex = os.path.join(work, "stub")
        os.makedirs(stub_dex)
        run([d8, "--min-api", "24", "--output", stub_dex, android_jar])

        # 3. the app: Main.java -> dex, + ndk.apk's binary manifest, + the bionic .so under
        #    lib/x86_64/ (where pkg looks). STORED + zipalign 4: ART mmaps the dex.
        app_java = os.path.join(src_root, "tests/fixtures/art_ndk/Main.java")
        app_cls = os.path.join(work, "appclasses")
        os.makedirs(app_cls)
        # The annotation is on the class path and not in the app.
        note_cls = os.path.join(work, "annotation")
        os.makedirs(note_cls)
        run([javac, "--release", "8", "-d", note_cls,
             os.path.join(src_root, "tests/fixtures/art_ndk/annotation/CriticalNative.java")])
        run([javac, "--release", "8", "-cp", f"{android_jar}:{note_cls}", "-d", app_cls, app_java])
        app = os.path.join(work, "app")
        os.makedirs(app)
        run([d8, "--min-api", "24", "--lib", android_jar, "--classpath", note_cls, "--output", app]
            + glob.glob(os.path.join(app_cls, "**/*.class"), recursive=True))
        run(["unzip", "-o", ndk_apk, "AndroidManifest.xml", "-d", app])
        os.makedirs(os.path.join(app, "lib", abi))
        libs = [f"lib/{abi}/{so}" for so in ("libndktest.so", "libndkvia1.so", "libndkvia2.so",
                                             "libndkdep.so")]
        run(["cp"] + [os.path.join(so_dir, os.path.basename(so)) for so in libs]
            + [os.path.join(app, "lib", abi)])
        unaligned = os.path.join(work, "unaligned.apk")
        apk = os.path.join(work, "ndk_art.apk")
        # -j flattens the top-level entries; the second pass runs in `app` (no -j) so the .so
        # keeps its lib/x86_64/ path, which is what pkg's ABI selection matches on.
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(app, "AndroidManifest.xml"), os.path.join(app, "classes.dex")])
        split_apk = os.path.join(work, f"split_config.{abi}.apk")
        if split:
            split_unaligned = os.path.join(work, "split-unaligned.apk")
            run(["zip", "-X", "-0", "-j", "-q", split_unaligned,
                 os.path.join(app, "AndroidManifest.xml")])
            run(["zip", "-X", "-0", "-q", split_unaligned] + libs, cwd=app)
            run([zipalign, "-f", "4", split_unaligned, split_apk])
        else:
            run(["zip", "-X", "-0", "-q", unaligned] + libs, cwd=app)
        run([zipalign] + (["-p"] if in_apk else []) + ["-f", "4", unaligned, apk])

        # 4. run it on host ART with the bionic loader armed. ACL_BIONIC_APP_LIBS is NOT set
        #    here on purpose — a4l must export it itself from the extracted lib dir.
        env = dict(os.environ)
        env["ACL_ART_FRAMEWORK"] = (os.path.join(shim_dex, "classes.dex") + ":"
                                    + os.path.join(stub_dex, "classes.dex"))
        env["ACL_BIONIC_LINKER"] = os.path.join(stage, "linker64")
        env["ACL_BIONIC_SYSROOT"] = os.path.join(stage, "bionic")
        env["ACL_BIONIC_STUB"] = os.path.join(stage, "stub")
        env["XDG_CACHE_HOME"] = os.path.join(work, "cache")  # keep lib extraction in the sandbox
        if in_apk:
            env["ACL_NDK_TEST_IN_APK"] = f"{apk}!/lib/{abi}"
        if split:
            env["ACL_SPLIT_APKS"] = split_apk
        env.pop("ACL_BIONIC_APP_LIBS", None)
        if target_home != home:
            env["ACL_ART_HOME"] = target_home
            # ACL_ARM64_LIBRARY_PATH: more directories for the arm64 binary's own libraries.
            more = os.environ.get("ACL_ARM64_LIBRARY_PATH", "")
            env["LD_LIBRARY_PATH"] = os.path.join(target_home, "lib64") + (":" + more if more else "")
        if worker:
            env["ACL_NDK_TEST_WORKER"] = "1"  # the fixture also calls the native off-main-thread
        if donor:
            env["ACL_NDK_TEST_DONOR"] = "1"
            # The display a4l advertises, for the AConfiguration check: 1200x720 px at
            # 240 dpi is 800x480 dp, landscape (2), large (3).
            env["ACL_DISPLAY_SIZE"] = "1200x720"
            env["ACL_DENSITY_DPI"] = "240"
        if tz:
            env["ACL_NDK_TEST_TZ"] = "1"
            localtime = os.path.join(work, "localtime")
            os.symlink("/usr/share/zoneinfo/Asia/Tokyo", localtime)
            env["ACL_TZ_LOCALTIME_PATH"] = localtime
            env["ACL_TZ_FILE_PATH"] = os.path.join(work, "no-timezone")
            env.pop("TZ", None)
        if cycles:
            env["ACL_NDK_TEST_CYCLES"] = "1"
        if aaudio:
            env["ACL_NDK_TEST_AAUDIO"] = "1"
            env["ACL_AUDIO"] = "null"  # no sound device needed, and none made to sound
        if opensles:
            env["ACL_NDK_TEST_OPENSLES"] = "1"
            env["ACL_AUDIO"] = "null"  # no sound device needed, and none made to sound
        if storm:
            env["ACL_NDK_TEST_STORM"] = "1"
        if handler:
            env["ACL_NDK_TEST_HANDLER"] = "1"
            env.pop("ACL_NO_CRASHPAD_SHIM_KEEPER", None)
        if nullcheck:
            env["ACL_NDK_TEST_NULLCHECK"] = "1"
        if trace:
            if not os.path.isfile(os.path.join(target_home, "lib64", "libopenjdkjvmti.so")):
                sys.stdout.write("SKIP: ART's JVMTI plugin (libopenjdkjvmti.so) is not built\n")
                return SKIP
            env["ACL_NDK_TEST_TRACE"] = "1"
            env["ACL_JVMTI_DIAG"] = "1"
            env["ACL_JVMTI_TRACE"] = ("Lcom/acl/ndktest/Main;.helper,"
                                      "Lcom/acl/ndktest/Main;.traced")
        if tz:
            tzroot = os.path.join(env.get("ACL_ART_HOME", home), "com.android.tzdata")
            bwrap = shutil.which("bwrap")
            if not bwrap or not os.path.isfile(os.path.join(tzroot, "etc", "tz", "tzdata")):
                sys.stdout.write("SKIP: bwrap or the ART home's tzdata not found\n")
                return SKIP
            box = [bwrap, "--dev-bind", "/dev", "/dev", "--proc", "/proc"]
            for d in sorted(os.listdir("/")):
                full = "/" + d
                if full in ("/proc", "/dev", "/apex"):
                    continue
                if os.path.islink(full):
                    box += ["--symlink", os.readlink(full), full]
                elif os.path.isdir(full):
                    box += ["--bind", full, full]
            box += ["--ro-bind", tzroot, "/apex/com.android.tzdata"]
            wrapper = box + wrapper
        p = subprocess.run(wrapper + [acl, "run", apk, "--vm=art"],
                           env=env, capture_output=True, text=True, timeout=300)
        out = p.stdout + p.stderr
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: fixture build step failed: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        subprocess.run(["rm", "-rf", work], check=False)

    ok = True
    if aaudio:
        if p.returncode != 0:
            sys.stderr.write(f"FAIL: AAudio output: acl exit {p.returncode}\n")
            ok = False
        for c in AAUDIO_CHECKS:
            if c not in out:
                sys.stderr.write(f"FAIL: missing '{c}'\n")
                ok = False
    elif opensles:
        if p.returncode != 0:
            sys.stderr.write(f"FAIL: OpenSL ES: acl exit {p.returncode}\n")
            ok = False
        for c in OPENSLES_CHECKS:
            if c not in out:
                sys.stderr.write(f"FAIL: missing '{c}'\n")
                ok = False
    elif storm:
        if p.returncode != 0:
            sys.stderr.write(f"FAIL: RegisterNatives storm: acl exit {p.returncode}\n")
            ok = False
        for c in STORM_CHECKS:
            if c not in out:
                sys.stderr.write(f"FAIL: missing '{c}'\n")
                ok = False
    elif handler:
        if p.returncode != 0:
            sys.stderr.write(f"FAIL: fault-handler keeper: acl exit {p.returncode}\n")
            ok = False
        for c in HANDLER_CHECKS:
            if c not in out:
                sys.stderr.write(f"FAIL: missing '{c}'\n")
                ok = False
    elif nullcheck:
        if p.returncode != 0:
            sys.stderr.write(f"FAIL: null checks: acl exit {p.returncode}\n")
            ok = False
        for c in NULLCHECK_CHECKS:
            if c not in out:
                sys.stderr.write(f"FAIL: missing '{c}'\n")
                ok = False
    elif trace:
        if p.returncode != 0:
            sys.stderr.write(f"FAIL: method trace: acl exit {p.returncode}\n")
            ok = False
        for c in TRACE_CHECKS:
            if c not in out:
                sys.stderr.write(f"FAIL: missing '{c}'\n")
                ok = False
    elif cycles:
        if p.returncode != 0:
            sys.stderr.write(f"FAIL: attach and detach cycles: acl exit {p.returncode}\n")
            ok = False
        for c in CYCLES_CHECKS + CYCLES_MUST_NOT:
            if (c in out) != (c in CYCLES_CHECKS):
                sys.stderr.write(f"FAIL: '{c}' " + ("missing" if c in CYCLES_CHECKS
                                                  else "present") + "\n")
                ok = False
        for ln in out.splitlines():
            if "CYCLES: " in ln or "too-small stack" in ln:
                sys.stdout.write(ln[-160:] + "\n")
    elif tz:
        if p.returncode != 0:
            sys.stderr.write(f"FAIL: the clock run: acl exit {p.returncode}\n")
            ok = False
        for c in TZ_CHECKS:
            if c not in out:
                got = [ln[-120:] for ln in out.splitlines() if "TZ: " in ln]
                sys.stderr.write(f"FAIL: '{c}' missing; got {got}\n")
                ok = False
    elif donor:
        if p.returncode != 0:
            sys.stderr.write(f"FAIL: attach after detach: acl exit {p.returncode}\n")
            ok = False
        for c in DONOR_CHECKS + WORKER_MUST_NOT:
            if (c in out) != (c in DONOR_CHECKS):
                sys.stderr.write(f"FAIL: '{c}' " + ("missing" if c in DONOR_CHECKS
                                                  else "present") + "\n")
                ok = False
    elif worker:
        if p.returncode != 0:
            sys.stderr.write(f"FAIL: off-main-thread native call: acl exit {p.returncode}\n")
            ok = False
        for c in WORKER_CHECKS:
            if c not in out:
                sys.stderr.write(f"FAIL: missing '{c}'\n")
                ok = False
        for c in WORKER_MUST_NOT:
            if c in out:
                sys.stderr.write(f"FAIL: '{c}' present\n")
                ok = False
    else:
        if p.returncode != 0:
            sys.stderr.write(f"FAIL: acl run --vm=art exit {p.returncode}\n")
            ok = False
        for c in CHECKS + (["native libs: from the split "] if split else []):
            if c not in out:
                sys.stderr.write(f"FAIL: missing '{c}'\n")
                ok = False
        # Two libraries link the one that has it.
        times = out.count("bind-by-name: com.acl.ndktest.Main$Linked.linkedAnswer()I")
        if times != 1:
            sys.stderr.write(f"FAIL: linkedAnswer was bound {times} times, not once\n")
            ok = False
    if not ok:
        sys.stderr.write("--- captured output ---\n" + out + "\n")
        return 1
    if aaudio:
        sys.stdout.write("OK: an AAudio output stream opened, ran its data callback and "
                         "stopped\n")
    elif handler:
        sys.stdout.write("OK: a4l's fault handler was back in place after an app library "
                         "installed its own\n")
    elif nullcheck:
        sys.stdout.write("OK: a null dereference in Java was a NullPointerException on three "
                         "threads, with an app library loaded\n")
    elif cycles:
        sys.stdout.write("OK: one native thread attached to the VM, called into Java and "
                         "detached 400 times\n")
    elif donor:
        sys.stdout.write("OK: a native thread that attached after another had detached took a "
                         "native call from Java on its own TCB\n")
    elif worker:
        sys.stdout.write("OK: an ART thread attached itself to bionic on first native call; "
                         "nativeAnswer()=42 off the main thread, no TLS corruption\n")
    else:
        sys.stdout.write(f"OK: app's bionic lib/{abi}/*.so loaded in-process on host ART; "
                         "JNI round-trip answer()=4250 (RegisterNatives, and NOT the exported 9999 "
                         "decoy) + nativeAnswer()=42 (bound by name)\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
