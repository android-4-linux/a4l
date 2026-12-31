# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/engine_platform_view; the build recipe
# of run_native_egl_test.py and the Weston helpers of run_gl_surfaceview_test.py.
# No GPL-3.0 sources.
#
# A view of Android's in the picture of an app drawn by an engine, as Flutter shows a web page:
# the engine draws into ImageReaders whose images are drawn as hardware Bitmaps, under and
# over that view. a4l drew none of the app's views in such a window, and the engine's surface
# on a reader was the window's. A screenshot has the engine's blue, the view's red in it, and
# the yellow band the engine draws over the view with the rest of that picture clear.
#
# Needs what run_native_egl_test.py does. Exits 77 (skip) where any of it is missing.
#
# With ACL_PRESENT_GLES=1 it must also say that it draws with OpenGL ES.
#
# Usage: run_engine_platform_view_test.py <a4l> <source_root> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_gl_surfaceview_test import TOLERANCE, first, shot, start_weston
from run_video_plane_test import skip

# Where in the window, as fractions of it, and the color there.
WANT = {
    "the engine's picture": ((0.1, 0.75), (0x20, 0x20, 0xC0)),
    "the view under the clear part": ((0.5, 0.65), (0xC0, 0x20, 0x20)),
    "the band over the view": ((0.5, 0.35), (0xE0, 0xE0, 0x20)),
    "the band over the engine's picture": ((0.1, 0.1), (0xE0, 0xE0, 0x20)),
}


def main() -> int:
    if len(sys.argv) != 4:
        sys.stderr.write("usage: run_engine_platform_view_test.py <a4l> <src_root> <android.jar>\n")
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

    # The bionic the library links against, by full path, so that its sonames are bionic's.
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
    tools = os.path.join(src_root, "tools")
    work = tempfile.mkdtemp(prefix="a4l-platformview-")
    weston = app = None
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        # a4l's own libandroid.so, libEGL.so and libGLESv2.so, for the library to link.
        stage = os.path.join(work, "bionic-runtime")
        try:
            run([os.path.join(tools, "stage-bionic-runtime.sh"), stage],
                env=dict(os.environ, ACL_AOSP_ROOT=root))
        except subprocess.CalledProcessError as e:
            return skip("stage-bionic-runtime failed", e.stderr[-600:])
        staged = [os.path.join(stage, "bionic", n)
                  for n in ("libandroid.so", "libEGL.so", "libGLESv2.so")]
        for f in staged:
            if not os.path.isfile(f):
                return skip(f"staged {os.path.basename(f)} absent")
        so = os.path.join(work, "libflutter.so")
        run([clang, "--target=x86_64-linux-android31", "-fPIC", "-shared", "-nostdlib",
             "-fno-emulated-tls", "-O1", "-Wl,-soname,libflutter.so", "-I", inc_jni,
             "-I", inc_log, "-o", so, crtbegin,
             os.path.join(fixtures, "engine_platform_view/engine.c"), crtend,
             libc, liblog, libdl] + staged + ["-fuse-ld=lld"])

        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, os.path.join(appdir, "lib/x86_64"), dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "engine_platform_view/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        run(["cp", so, os.path.join(appdir, "lib/x86_64/")])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.platformview",
                                launcher="com.acl.platformview.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "platformview.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run(["zip", "-X", "-0", "-q", unaligned, "lib/x86_64/libflutter.so"], cwd=appdir)
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        log = os.path.join(work, "app.log")
        with open(log, "wb") as fh:
            app = subprocess.Popen([os.path.join(tools, "run-apk.sh"), apk, "--verify=off",
                                    "--present"], env=env, stdout=fh,
                                   stderr=subprocess.STDOUT, start_new_session=True)

        def out():
            with open(log, encoding="utf-8", errors="replace") as fh:
                return "".join(ln for ln in fh if "nTraverse" not in ln)

        began = time.monotonic()
        while time.monotonic() - began < 50 and app.poll() is None and (
                "120 frames into" not in out() or "60 pictures drawn" not in out()):
            if "PLATFORMVIEW: FAILED" in out():
                break
            time.sleep(0.2)
        if app.poll() == 77:
            return skip("run-apk.sh (vendored framework not built)", out()[-2000:])
        if "PLATFORMVIEW: FAILED" in out() or "120 frames into" not in out() \
                or "60 pictures drawn" not in out():
            sys.stderr.write(f"FAIL: the engine's pictures were not drawn\n{out()[-6000:]}\n")
            return 1
        gles = os.environ.get("ACL_PRESENT_GLES") == "1"
        if gles and "drawing with OpenGL ES" not in out():
            sys.stderr.write("FAIL: not drawn with OpenGL ES\n")
            return 1
        image = shot(display, work)
        for name, ((fx, fy), want) in WANT.items():
            got = None
            if image is not None:
                at = (int(fy * image[1]) * image[0] + int(fx * image[0])) * 3
                got = tuple(image[2][at:at + 3])
            if got is None or any(abs(g - c) > TOLERANCE for g, c in zip(got, want)):
                sys.stderr.write(f"FAIL: {name} is {got}, not {want}\n{out()[-5000:]}\n")
                return 1
        copied = " (copied)" if "its pixels are copied" in out() else ""
        sys.stdout.write("OK: an Android view between two pictures of an engine's" + copied
                         + (", with OpenGL ES" if gles else "") + "\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        for proc in (app, weston):
            if proc is not None and proc.poll() is None:
                try:
                    os.killpg(proc.pid, 15)
                    proc.wait(timeout=10)
                except (OSError, subprocess.TimeoutExpired):
                    proc.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
