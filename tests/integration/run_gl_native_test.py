# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/gl_surface_native; the build recipe
# and Weston helpers of run_native_egl_test.py. No GPL-3.0 sources.
#
# A GLSurfaceView whose context Java's EGL makes current and whose renderer draws in native
# code, as a game's does (Zwift). a4l bound that context only where Java GL looks for it, so
# the app's native GL had none: glGetString(GL_VERSION) was null, and Zwift crashed on it.
#
# The fixture's renderer asks for the version natively, then clears to green natively each
# frame; a red banner view lies over the top of it. The test starts a headless Weston, runs
# the fixture with --present (the GL present path a GLSurfaceView filling the window takes),
# and checks the version, the frames, and a screenshot that is green.
#
# The library links libnativewindow.so, as Google Maps' does, and drives a Java SurfaceTexture on
# the GL thread through ASurfaceTexture_* (gl_native.c).
#
# --plane: the same with ACL_SURFACEVIEW=plane, which keeps the app on the View-tree present
# with its GL on the plane under the views. The GL present draws no view over the picture, so
# a game's text field over it (Zwift's) was not seen; here the banner must show, red over the
# green.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain and a built bionic, Weston with
# its kiosk shell and weston-screenshooter, and a render node. Exits 77 (skip) where any of
# these is missing.
#
# Both modes also check that the app runs with Mesa's allow_glsl_relaxed_es=true, which a4l
# sets: Android's drivers link a uniform that is highp in the vertex shader and mediump in the
# fragment shader (each stage's default), as Zwift's cube-map shader has it, and Mesa refuses
# it without the option. Whether the option then links such a program depends on the driver
# (V3D and llvmpipe do; radeonsi lowers mediump to 16 bits and still fails on the types), so
# the program itself is not linked here.
#
# --egl14: a plain SurfaceView whose render thread sets EGL up through android.opengl.EGL14
# and makes a window surface on the view's Surface, as a map view's renderer does (Mapbox).
# It runs on the plane.
#
# Usage: run_gl_native_test.py <a4l> <source_root> <android.jar> [--plane] [--egl14]
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading

from run_gl_surfaceview_test import H, TOLERANCE, W, first, shot, start_weston
from run_video_plane_test import skip

GREEN = (0x20, 0xC0, 0x20)
RED = (0xC0, 0x20, 0x20)
BANNER = 96


def main() -> int:
    plane = "--plane" in sys.argv[4:]
    egl14 = "--egl14" in sys.argv[4:]
    plane = plane or egl14  # a plain SurfaceView's GL goes on the plane
    if len(sys.argv) < 4 or not set(sys.argv[4:]) <= {"--plane", "--egl14"}:
        sys.stderr.write("usage: run_gl_native_test.py <a4l> <src_root> <android.jar> "
                         "[--plane] [--egl14]\n")
        return 2
    acl, src_root, android_jar = sys.argv[1:4]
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
    libdl = os.path.join(inter, "bionic/libdl/libdl/android_x86_64_shared/libdl.so")
    crtbegin = os.path.join(inter, "bionic/libc/crtbegin_so/android_x86_64/crtbegin_so.o")
    crtend = os.path.join(
        inter, "bionic/libc/crtend_so/android_x86_64/obj/bionic/libc/arch-common/bionic/crtend_so.o")
    inc_jni = os.path.join(root, "libnativehelper/include_jni")
    for f in (libc, libdl, crtbegin, crtend):
        if not os.path.exists(f):
            return skip(f"no built bionic ({os.path.basename(f)})")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    tools = os.path.join(src_root, "tools")
    work = tempfile.mkdtemp(prefix="a4l-glnative-")
    weston = app = None
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        stage = os.path.join(work, "bionic-runtime")
        try:
            run([os.path.join(tools, "stage-bionic-runtime.sh"), stage],
                env=dict(os.environ, ACL_AOSP_ROOT=root))
        except subprocess.CalledProcessError as e:
            return skip("stage-bionic-runtime failed", e.stderr[-600:])
        gles = os.path.join(stage, "bionic", "libGLESv2.so")
        if not os.path.isfile(gles):
            return skip("staged libGLESv2.so absent")
        # The fixture links libnativewindow.so, as an NDK library that uses windows does.
        window = os.path.join(stage, "bionic", "libnativewindow.so")
        android = os.path.join(stage, "bionic", "libandroid.so")
        vulkan = os.path.join(stage, "bionic", "libvulkan.so")
        for lib in (window, vulkan):
            if not os.path.isfile(lib):
                sys.stderr.write(f"FAIL: no {os.path.basename(lib)} in the staged runtime\n")
                return 1
        so = os.path.join(work, "libglnative.so")
        run([clang, "--target=x86_64-linux-android31", "-fPIC", "-shared", "-nostdlib",
             "-fno-emulated-tls", "-O1", "-Wl,-soname,libglnative.so", "-I", inc_jni,
             "-o", so, crtbegin, os.path.join(fixtures, "gl_surface_native/gl_native.c"),
             crtend, libc, libdl, gles, window, android, vulkan,
             "-fuse-ld=lld"])

        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, os.path.join(appdir, "lib/x86_64"), dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "gl_surface_native/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        run(["cp", so, os.path.join(appdir, "lib/x86_64/")])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.glnative",
                                launcher="com.acl.glnative.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "glnative.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run(["zip", "-X", "-0", "-q", unaligned, "lib/x86_64/libglnative.so"], cwd=appdir)
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="90", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        if plane:
            env["ACL_SURFACEVIEW"] = "plane"
            env["ACL_FRAME_STATS"] = "1"
        if egl14:
            env["ACL_TEST_EGL14"] = "1"
        app = subprocess.Popen([os.path.join(tools, "run-apk.sh"), apk,
                                "--verify=off", "--present"], env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                               errors="replace", start_new_session=True)
        lines = []
        drawn = threading.Event()
        timed = threading.Event()

        def read():
            for line in app.stdout:
                lines.append(line)
                if "GLNATIVE: 60 frames" in line:
                    drawn.set()
                if "plane-stats: " in line:
                    timed.set()
            drawn.set()
            timed.set()

        threading.Thread(target=read, daemon=True).start()
        drawn.wait(80)
        if plane and not egl14:
            timed.wait(15)
        out = "".join(lines)
        if app.poll() == 77:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        path = "-> GL on the plane under the View-tree present" if plane else "-> GL present"
        if path not in out:
            sys.stderr.write(f"FAIL: the view did not take the path '{path}'\n{out[-4000:]}\n")
            return 1
        m = re.search(r"GLNATIVE: version (.*)", out)
        if not m or not m.group(1).startswith("OpenGL ES"):
            got = m.group(1) if m else "nothing"
            sys.stderr.write(f"FAIL: native glGetString(GL_VERSION) gave {got}\n{out[-4000:]}\n")
            return 1
        # a4l sets Mesa's allow_glsl_relaxed_es for the app (see the header).
        if "GLNATIVE: allow_glsl_relaxed_es=true" not in out:
            sys.stderr.write(f"FAIL: the app runs without allow_glsl_relaxed_es=true\n"
                             f"{out[-4000:]}\n")
            return 1
        if "GLNATIVE: fonts and Vulkan result=0" not in out:
            sys.stderr.write("FAIL: the NDK's system fonts, or a libvulkan.so with no driver\n"
                             f"{out[-4000:]}\n")
            return 1
        if not egl14 and "GLNATIVE: ASurfaceTexture result=0" not in out:
            sys.stderr.write("FAIL: native code could not drive a SurfaceTexture\n"
                             f"{out[-4000:]}\n")
            return 1
        if egl14 and "GLNATIVE: a second window on a SurfaceTexture made=true" not in out:
            sys.stderr.write("FAIL: no window was made on a Surface that is a SurfaceTexture's\n"
                             f"{out[-4000:]}\n")
            return 1
        if egl14 and "GLNATIVE: on the second window native GL=true swap=true" not in out:
            sys.stderr.write("FAIL: native code found no GL context on the second window, or "
                             f"its swap failed\n{out[-4000:]}\n")
            return 1
        if egl14 and "GLNATIVE: fences on the second window: ok" not in out:
            sys.stderr.write("FAIL: Java's OpenGL ES 3 or EGL15 calls missed the context on the "
                             f"second window\n{out[-4000:]}\n")
            return 1
        if egl14 and ("a second window for the SurfaceView" in out
                      or "eglSwapBuffers failed" in out):
            sys.stderr.write("FAIL: the second window took the view's window\n"
                             f"{out[-4000:]}\n")
            return 1
        if ("GLNATIVE: current EGL10=true EGL14=true bad=true error=true then=true"
                not in out):
            sys.stderr.write("FAIL: Java's EGL does not see the context native GL draws with\n"
                             f"{out[-4000:]}\n")
            return 1
        if "GLNATIVE: 60 frames" not in out:
            sys.stderr.write(f"FAIL: the renderer did not draw 60 frames\n{out[-4000:]}\n")
            return 1
        # ACL_FRAME_STATS times the frames on the plane: the swaps are held to the refresh, and
        # frames reach the compositor.
        if plane and not egl14:
            m_stats = re.search(r"plane-stats: 120 frames at ([0-9.]+)/s, .*; "
                                r"(\d+) swapped, (-?\d+) committed, \d+ pauses", out)
            if not m_stats:
                sys.stderr.write(f"FAIL: no timing of the frames on the plane\n{out[-4000:]}\n")
                return 1
            rate, swapped, shown = float(m_stats[1]), int(m_stats[2]), int(m_stats[3])
            # One frame of the series before may be committed in this one.
            if not 0 < rate < 62 or swapped < 120 or not 0 < shown <= swapped + 1:
                sys.stderr.write(f"FAIL: {m_stats[0]}\n")
                return 1
        image = shot(display, work)
        if image is None:
            sys.stderr.write("FAIL: no screenshot\n")
            return 1
        w, h, px = image
        if (w, h) != (W, H):
            sys.stderr.write(f"FAIL: the screen is {w}x{h}, not {W}x{H}\n")
            return 1
        want = [((W // 2, H // 2), GREEN), ((W // 8, BANNER + 40), GREEN),
                ((7 * W // 8, 7 * H // 8), GREEN)]
        if plane:
            want.append(((W // 2, BANNER // 2), RED))
        wrong = []
        for (x, y), colour in want:
            got = tuple(px[(y * w + x) * 3:(y * w + x) * 3 + 3])
            if any(abs(g - c) > TOLERANCE for g, c in zip(got, colour)):
                wrong.append(f"{x},{y} is {got}, not {colour}")
        if wrong:
            sys.stderr.write("FAIL: " + "; ".join(wrong) + f"\n{out[-4000:]}\n")
            return 1
        sys.stdout.write(f"OK: native GL on a GLSurfaceView's context: {m.group(1)}, "
                         "60 frames, green on screen"
                         + (", the banner view over it (plane)" if plane else "")
                         + (", set up through android.opengl.EGL14 on a SurfaceView's Surface"
                            if egl14 else "") + "\n")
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
