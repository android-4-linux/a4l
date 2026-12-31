# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/ndk_calls. No GPL-3.0 sources.
#
# NDK calls Google Maps and YouTube link: AImageDecoder (a picture's header, its pixels,
# scaled, cropped, turned upright and from a file, and one that is no picture), on a thread
# Java does not know, and AChoreographer's refresh rate callbacks. a4l had stubs of five of
# AImageDecoder's calls, which refused every picture, and none of the rest. The refresh rate
# case's thread then ends, which crashed: its frame clock used the looper already freed.
#
# And how natives are called, as Facebook and Firefox need it: one with 73 arguments, those of
# a class that names a class the app does not have, and a thread that ends with a signal stack
# the app set.
#
# And what Firefox's engine links: libsync, on fences a render node gives, and AMediaDrm and
# AMediaCrypto, which have no scheme here, as android.media.MediaDrm has none.
#
# And zlib's inflate from native code, into the middle of a guarded buffer: the bytes are
# right and nothing else in the buffer is written (tools/aosp/patches/README.md, the chunk
# inflate). Its rate is in the OK line.
#
# And that a library is set up once, however often it is loaded, from inside its own
# JNI_OnLoad too (Discord), that it finds its own package's classes then and not the app's of
# the same name (the WebView in Gmail), and the TrafficStats calls Google Drive links,
# and public API of the network and Bluetooth classes a4l has its own of.
#
# Needs: a host ART build (ACL_ART_HOME), a built bionic and the AOSP toolchain
# (ACL_AOSP_ROOT), and a render node. Exits 77 (skip) where any is missing.
#
# Usage: run_ndk_calls_test.py <a4l> <android.jar>
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

from run_app_service_test import first, skip, start_weston

SKIP = 77
CASES = ["header", "decode", "scale-crop", "orientation", "file", "bad-input", "refresh-rate",
         "bitmap-ARGB_8888", "bitmap-RGB_565", "bitmap-ALPHA_8",
         "many-arguments", "missing-type", "signal-stack", "signal-attached",
         "signal-unattached", "sync", "drm", "java-drm",
         "shared-memory", "system-library", "late-paths", "native-inflate", "load-once",
         "own-classes", "traffic-stats", "public-api"]


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_ndk_calls_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    runtime_dir = os.environ.get("XDG_RUNTIME_DIR", "")
    if not runtime_dir or not os.path.isdir(runtime_dir):
        return skip("XDG_RUNTIME_DIR not set")
    if not os.path.isfile(android_jar):
        return skip("no staged android.jar")
    root = os.path.abspath(os.environ.get("ACL_AOSP_ROOT", os.path.join(home, "..", "..", "..")))
    d8 = os.path.join(home, "bin", "d8")
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    clang = os.path.join(root, "prebuilts/clang/host/linux-x86/clang-r450784d/bin/clang")
    inter = os.path.join(root, "out/soong/.intermediates/bionic/libc")
    crtbegin = os.path.join(inter, "crtbegin_so/android_x86_64/crtbegin_so.o")
    crtend = os.path.join(inter, "crtend_so/android_x86_64/obj/bionic/libc/arch-common/bionic/"
                                 "crtend_so.o")
    for name, path in (("clang", clang), ("crtbegin_so.o", crtbegin), ("crtend_so.o", crtend)):
        if not os.path.exists(path):
            return skip(f"{name} not found under {root}")
    for name, tool in (("d8", d8), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    sys.path.insert(0, fixtures)
    from make_axml import build_axml  # noqa: E402

    work = tempfile.mkdtemp(prefix="a4l-ndkcalls-")
    weston = None
    try:
        # 1. A bionic runtime to link the library against, and the library.
        stage = os.path.join(work, "bionic-runtime")
        try:
            run([os.path.join(src_root, "tools/stage-bionic-runtime.sh"), stage],
                env=dict(os.environ, ACL_AOSP_ROOT=root))
        except subprocess.CalledProcessError:
            return skip(f"no built bionic in {root}")
        sysroot = os.path.join(stage, "bionic")
        libdir = os.path.join(work, "app/lib/x86_64")
        os.makedirs(libdir)
        for name, needs in (("ndkcalls", ("libc.so", "liblog.so", "libandroid.so",
                                          "libjnigraphics.so", "libsync.so", "libmediandk.so",
                                          "libdl.so", "libz.so")),
                            ("twin", ("libc.so",))):
            run([clang, "--target=x86_64-linux-android31", "-fPIC", "-shared", "-nostdlib",
                 "-fno-emulated-tls", "-nostdlibinc", "-O1", "-Wall", "-Werror",
                 f"-Wl,-soname,lib{name}.so",
                 "-I" + os.path.join(root, "bionic/libc/include"),
                 "-I" + os.path.join(root, "bionic/libc/kernel/uapi"),
                 "-I" + os.path.join(root, "bionic/libc/kernel/uapi/asm-x86"),
                 "-I" + os.path.join(root, "bionic/libc/kernel/android/uapi"),
                 "-I" + os.path.join(root, "system/logging/liblog/include"),
                 "-I" + os.path.join(root, "out/soong/ndk/sysroot/usr/include"),
                 "-o", os.path.join(libdir, f"lib{name}.so"), crtbegin,
                 os.path.join(fixtures, f"ndk_calls/{name}.c"), crtend]
                + [os.path.join(sysroot, lib) for lib in needs] + ["-fuse-ld=lld"])

        # 2. The fixture APK.
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app):
            os.makedirs(d, exist_ok=True)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "ndk_calls/Main.java"),
             os.path.join(fixtures, "ndk_calls/Nested.java"),
             os.path.join(fixtures, "ndk_calls/Twin.java"),
             os.path.join(fixtures, "ndk_calls/Gone.java")])
        os.remove(os.path.join(cls, "com/acl/ndkcalls/Gone.class"))
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.ndkcalls",
                                launcher="com.acl.ndkcalls.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "ndk-calls.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex",
             "lib/x86_64/libndkcalls.so", "lib/x86_64/libtwin.so"],
            cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        # 3. Run it.
        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off"],
                           env=env, capture_output=True, text=True, timeout=180)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        if "NC: done" not in out:
            sys.stderr.write(f"FAIL: the fixture did not finish\n{out[-5000:]}\n")
            return 1
        failed = []
        for case in CASES:
            m = re.search(rf"NC: {case} (ok|FAIL .*)", out)
            if not m:
                failed.append(f"{case}: no report")
            elif m.group(1) != "ok":
                failed.append(f"{case}: {m.group(1)[5:]}")
        if failed:
            sys.stderr.write("FAIL:\n  " + "\n  ".join(failed) + "\n")
            return 1
        rate = re.search(r"NC: native-inflate ok (\d+ MB/s)", out)
        sys.stdout.write(f"OK: {len(CASES)} cases of NDK calls as Android has them; zlib's "
                         f"inflate from native code at {rate.group(1) if rate else '?'}\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        if weston is not None:
            weston.terminate()
            try:
                weston.wait(timeout=5)
            except subprocess.TimeoutExpired:
                weston.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
