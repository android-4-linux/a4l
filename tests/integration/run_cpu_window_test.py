# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/cpu_window; the Weston helpers of
# run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# A video player with a decoder of its own writes its pictures into a SurfaceView's window
# with the CPU: ANativeWindow_setBuffersGeometry with the picture's size and format, then
# ANativeWindow_lock and ANativeWindow_unlockAndPost for each. a4l refused the lock on a
# view's window: Prime Video played sound with no picture.
#
# The fixture draws a 320x180 picture of four colors into a 640x360 view, in RGBA_8888,
# RGB_565 and RGBX_8888, and the test reads each off a headless Weston's screen: the colors,
# their places and the size they are shown at.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain and a built bionic, Weston with
# its kiosk shell and weston-screenshooter, and a render node. Exits 77 (skip) where any of
# these is missing.
#
# Usage: run_cpu_window_test.py <a4l> <src_root> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time

from run_gl_surfaceview_test import first, shot, start_weston
from run_video_plane_test import COLORS, quadrants, skip

TOLERANCE = 12
PLACES = ("tl", "tr", "bl", "br")


def wrong_in(image, step):
    """What is wrong with the picture of `step`, whose colors are `step` places on."""
    if image is None:
        return "no screenshot"
    got, why = quadrants(image)
    if got is None:
        return why
    for i, place in enumerate(PLACES):
        want = COLORS[PLACES[(i + step) % 4]]
        if any(abs(g - c) > TOLERANCE for g, c in zip(got[place], want)):
            return f"{place} is {got[place]}, not {want}"
    return None


def main() -> int:
    if len(sys.argv) != 4:
        sys.stderr.write("usage: run_cpu_window_test.py <a4l> <src_root> <android.jar>\n")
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
    work = tempfile.mkdtemp(prefix="a4l-cpuwin-")
    weston = app = None
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        # a4l's own libandroid.so, for the library to link.
        stage = os.path.join(work, "bionic-runtime")
        try:
            run([os.path.join(tools, "stage-bionic-runtime.sh"), stage],
                env=dict(os.environ, ACL_AOSP_ROOT=root))
        except subprocess.CalledProcessError as e:
            return skip("stage-bionic-runtime failed", e.stderr[-600:])
        staged = [os.path.join(stage, "bionic", n)
                  for n in ("libandroid.so",)]
        for f in staged:
            if not os.path.isfile(f):
                return skip(f"staged {os.path.basename(f)} absent")
        so = os.path.join(work, "libcpuwin.so")
        run([clang, "--target=x86_64-linux-android31", "-fPIC", "-shared", "-nostdlib",
             "-fno-emulated-tls", "-O1", "-Wl,-soname,libcpuwin.so", "-I", inc_jni,
             "-I", inc_log, "-o", so, crtbegin,
             os.path.join(fixtures, "cpu_window/cpu_window.c"), crtend,
             libc, liblog, libdl] + staged + ["-fuse-ld=lld"])

        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, os.path.join(appdir, "lib/x86_64"), dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "cpu_window/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        run(["cp", so, os.path.join(appdir, "lib/x86_64/")])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.cpuwin",
                                launcher="com.acl.cpuwin.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "cpuwin.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run(["zip", "-X", "-0", "-q", unaligned, "lib/x86_64/libcpuwin.so"], cwd=appdir)
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        app = subprocess.Popen([os.path.join(tools, "run-apk.sh"), apk,
                                "--verify=off", "--present"], env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                               errors="replace", start_new_session=True)
        lines = []
        threading.Thread(target=lambda: lines.extend(iter(app.stdout.readline, "")),
                         daemon=True).start()

        def said(what, seconds):
            until = time.monotonic() + seconds
            while time.monotonic() < until:
                if any(what in ln or "CPUWIN: FAILED" in ln for ln in list(lines)):
                    break
                if app.poll() is not None:
                    break
                time.sleep(0.1)
            return any(what in ln for ln in list(lines))

        for step in range(3):
            if not said(f"CPUWIN: drawn {step}", 40 if step == 0 else 10):
                out = "".join(lines)
                if app.poll() == 77:
                    return skip("run-apk.sh (vendored framework not built)", out[-2000:])
                sys.stderr.write(f"FAIL: picture {step} was not drawn\n{out[-5000:]}\n")
                return 1
            wrong, until = "no screenshot", time.monotonic() + 3
            while wrong and time.monotonic() < until:
                time.sleep(0.2)
                wrong = wrong_in(shot(display, work), step)
            if wrong:
                sys.stderr.write(f"FAIL: picture {step}: {wrong}\n{''.join(lines)[-4000:]}\n")
                return 1
            if not said(f"CPUWIN: after {step}: true", 10):
                sys.stderr.write(f"FAIL: view {step} was gone and its window still locked\n"
                                 + "".join(ln for ln in lines if "CPUWIN" in ln))
                return 1
        sys.stdout.write("OK: pictures an app writes into its SurfaceView's window are shown, "
                         "in three formats and scaled to the view\n")
        return 0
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
