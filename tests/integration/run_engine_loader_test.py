# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/engine_loader; the build recipe and
# Weston helpers of run_native_egl_test.py. No GPL-3.0 sources.
#
# A GL engine laid out as Unity's is: the app loads only a loader library that links no GL,
# the loader opens the engine library (which links libEGL.so and libGLESv2.so) with bionic's
# dlopen, and the engine draws into a plain SurfaceView inside a com.unity3d.player.UnityPlayer
# view. a4l wired its GL forwarders only when a library it loaded linked GL, so the engine's
# first eglGetDisplay read through an empty bridge (SIGSEGV), and it took the plain
# SurfaceView for a video one, so the engine had no window surface. And eglGetProcAddress
# gave null for eglPresentationTimeANDROID, which Unity's frame pacer took as no EGL at all.
#
# The test starts a headless Weston, runs the fixture with --present, and asserts the
# engine got the display, a window surface, and its swaps.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain and a built bionic, Weston with
# its kiosk shell, and a render node. Exits 77 (skip) where any is missing, which includes CI.
#
# Usage: run_engine_loader_test.py <a4l> <source_root> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_gl_surfaceview_test import first, start_weston
from run_video_plane_test import skip


def main() -> int:
    if len(sys.argv) != 4:
        sys.stderr.write("usage: run_engine_loader_test.py <a4l> <src_root> <android.jar>\n")
        return 2
    acl, src_root, android_jar = sys.argv[1:]
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    if not os.path.isfile(android_jar):
        return skip("no staged android.jar")
    if not glob.glob("/dev/dri/renderD*"):
        return skip("no render node")
    runtime_dir = os.environ.get("XDG_RUNTIME_DIR", "")
    if not runtime_dir or not os.path.isdir(runtime_dir):
        return skip("XDG_RUNTIME_DIR not set")
    root = os.path.abspath(os.environ.get("ACL_AOSP_ROOT", os.path.join(home, "..", "..", "..")))
    d8 = os.path.join(home, "bin", "d8")
    clang = first(os.path.join(root, "prebuilts/clang/host/linux-x86/clang-r450784d/bin/clang"))
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("clang", clang), ("d8", d8), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")
    inter = os.path.join(root, "out/soong/.intermediates")
    libc = os.path.join(inter, "bionic/libc/libc/android_x86_64_shared/libc.so")
    liblog = os.path.join(inter, "system/logging/liblog/liblog/android_x86_64_shared/liblog.so")
    libdl = os.path.join(inter, "bionic/libdl/libdl/android_x86_64_shared/libdl.so")
    crtbegin = os.path.join(inter, "bionic/libc/crtbegin_so/android_x86_64/crtbegin_so.o")
    crtend = os.path.join(
        inter, "bionic/libc/crtend_so/android_x86_64/obj/bionic/libc/arch-common/bionic/crtend_so.o")
    inc_jni = os.path.join(root, "libnativehelper/include_jni")
    inc_log = os.path.join(root, "system/logging/liblog/include")
    for f in (libc, liblog, libdl, crtbegin, crtend):
        if not os.path.exists(f):
            return skip(f"no built bionic ({os.path.basename(f)})")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    fx = os.path.join(fixtures, "engine_loader")
    tools = os.path.join(src_root, "tools")
    work = tempfile.mkdtemp(prefix="a4l-engineloader-")
    weston = app = None
    out = ""
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        stage = os.path.join(work, "bionic-runtime")
        try:
            run([os.path.join(tools, "stage-bionic-runtime.sh"), stage],
                env=dict(os.environ, ACL_AOSP_ROOT=root))
        except subprocess.CalledProcessError as e:
            return skip("stage-bionic-runtime failed", e.stderr[-600:])
        staged = {n: os.path.join(stage, "bionic", n)
                  for n in ("libandroid.so", "libEGL.so", "libGLESv2.so")}
        for f in staged.values():
            if not os.path.isfile(f):
                return skip(f"staged {os.path.basename(f)} absent")
        appdir, cls, dexdir = (os.path.join(work, d) for d in ("app", "cls", "dex"))
        libdir = os.path.join(appdir, "lib/x86_64")
        for d in (libdir, cls, dexdir):
            os.makedirs(d)
        cc = [clang, "--target=x86_64-linux-android31", "-fPIC", "-shared", "-nostdlib",
              "-fno-emulated-tls", "-O1", "-I", inc_jni, "-I", inc_log, "-fuse-ld=lld"]
        # The loader links no GL: only libandroid (ANativeWindow_fromSurface) and libdl.
        run(cc + ["-Wl,-soname,libloader.so", "-o", os.path.join(libdir, "libloader.so"),
                  crtbegin, os.path.join(fx, "loader.c"), crtend,
                  libc, liblog, libdl, staged["libandroid.so"]])
        run(cc + ["-Wl,-soname,libengine.so", "-o", os.path.join(libdir, "libengine.so"),
                  crtbegin, os.path.join(fx, "engine.c"), crtend,
                  libc, liblog, staged["libEGL.so"], staged["libGLESv2.so"]])
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fx, "Main.java"),
             os.path.join(fx, "com/unity3d/player/UnityPlayer.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.engineloader",
                                launcher="com.acl.engineloader.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "engineloader.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run(["zip", "-X", "-0", "-q", unaligned, "lib/x86_64/libloader.so",
             "lib/x86_64/libengine.so"], cwd=appdir)
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="30", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        env.pop("ACL_SURFACEVIEW", None)
        app = subprocess.Popen([os.path.join(tools, "run-apk.sh"), apk, "--verify=off",
                                "--present"], env=env, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True, errors="replace",
                               start_new_session=True)
        lines = []
        deadline = time.monotonic() + 60
        for line in app.stdout:
            lines.append(line)
            if "of 10 swaps" in line or "Fatal signal" in line or \
                    time.monotonic() > deadline:
                break
        if app.poll() is None:
            os.killpg(app.pid, 15)
        try:
            rest, _ = app.communicate(timeout=10)
            lines.append(rest or "")
        except subprocess.TimeoutExpired:
            os.killpg(app.pid, 9)
            app.communicate()
        out = "".join(lines)
    except subprocess.CalledProcessError as e:
        return skip(f"build step failed: {' '.join(e.cmd[:2])}", (e.stderr or "")[-1500:])
    finally:
        if weston is not None:
            weston.terminate()
            try:
                weston.wait(timeout=5)
            except subprocess.TimeoutExpired:
                weston.kill()
    if "vendored framework" in out and "not built" in out:
        shutil.rmtree(work, ignore_errors=True)
        return skip("run-apk.sh (vendored framework not built)", out[-2000:])
    failures = []

    def check(ok, what):
        if not ok:
            failures.append(what)

    check("Fatal signal" not in out, "the app crashed")
    check("ENGINE: engine library opened" in out, "the loader did not open the engine")
    check("-> GL present" in out, "the SurfaceView in UnityPlayer was not taken for GL")
    check("ENGINE: display ok" in out, "the engine got no EGL display")
    check("ENGINE: window surface ok" in out, "the engine got no window surface")
    check("ENGINE: presentation time resolved" in out,
          "eglGetProcAddress gave no eglPresentationTimeANDROID")
    check("ENGINE: 10 of 10 swaps" in out, "the engine's swaps did not all succeed")
    if failures:
        sys.stdout.write("FAIL:\n  " + "\n  ".join(failures) + f"\n--- a4l ---\n{out[-5000:]}\n")
        return 1
    shutil.rmtree(work, ignore_errors=True)
    sys.stdout.write("PASS: engine opened by its loader drew into the player's SurfaceView\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
