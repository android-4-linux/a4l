# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/window_again; the build recipe of
# run_service_holds_app_test.py and its Weston helper. No GPL-3.0 sources.
#
# A second window of one process, drawn with OpenGL ES. a4l draws a window on a thread of its
# own, with one context for the process. The thread ended with its window and left the context
# current, and the next window's thread could be refused it: it was once another thread of the
# app had used EGL in between. a4l took that for a GPU that draws nothing and ended the app. On
# a phone that draws with OpenGL ES, Play services went as it opened its account screen, and
# the app that had asked for an account was told so.
#
# The app runs with no window and is asked to show three times, each time once its screen has
# closed. After the first it uses EGL on another thread. The test asserts that each window drew,
# in the one process.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston and a render node with
# OpenGL ES. Exits 77 (skip) where any is missing.
#
# Usage: run_window_again_test.py <a4l> <source_root> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time

from run_gl_surfaceview_test import first, start_weston
from run_video_plane_test import skip

PKG = "com.acl.again"
WINDOWS = 3


def main() -> int:
    if len(sys.argv) != 4:
        sys.stderr.write("usage: run_window_again_test.py <a4l> <src_root> <android.jar>\n")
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
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("d8", d8), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    work = tempfile.mkdtemp(prefix="a4l-window-again-")
    weston = app = broker = None
    lines = []
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "window_again/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=PKG, launcher=f"{PKG}.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "again.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(dexdir, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        sock = os.path.join(work, "run", "broker.sock")
        os.mkdir(os.path.dirname(sock), 0o700)
        with open(os.path.join(work, "broker.log"), "wb") as fh:
            broker = subprocess.Popen(
                [acl, "broker", "--socket=" + sock, "--uids=" + os.path.join(work, "uids")],
                stdout=fh, stderr=subprocess.STDOUT, start_new_session=True)
        for _ in range(100):
            if os.path.exists(sock) or broker.poll() is not None:
                break
            time.sleep(0.05)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="90", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_PRESENT_RT="1", ACL_PRESENT_GLES="1",
                   ACL_BROKER=sock, XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                "--verify=off", "--background"], env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                               errors="replace", start_new_session=True)
        threading.Thread(target=lambda: lines.extend(app.stdout), daemon=True).start()

        def seen(what):
            return sum(what in line for line in list(lines))

        def until(ok, seconds):
            end = time.monotonic() + seconds
            while time.monotonic() < end and app.poll() is None and not ok():
                time.sleep(0.05)
            return ok()

        def fail(why):
            time.sleep(0.3)
            out = "".join(lines)
            sys.stderr.write(f"FAIL: {why}\n{out[-6000:]}\n")
            return 1

        until(lambda: seen("running in the background"), 40)
        if app.poll() == 77:
            return skip("run-apk.sh (vendored framework not built)", "".join(lines)[-2000:])
        for n in range(1, WINDOWS + 1):
            # Asked again until it is there to be asked: it links to the broker as it starts.
            end = time.monotonic() + 15
            while seen("asked to show") < n and time.monotonic() < end and app.poll() is None:
                subprocess.run([acl, "open", "--socket=" + sock, PKG], capture_output=True,
                               timeout=20)
                until(lambda: seen("asked to show") >= n, 2)
            if not until(lambda: seen(f"AGAIN: window {n} drew 20 frames"), 15):
                if seen("no render node has OpenGL ES"):
                    return skip("no OpenGL ES here", "".join(lines)[-2000:])
                return fail(f"window {n} of {WINDOWS} was not drawn"
                            + (", and the app ended" if app.poll() is not None else ""))
            if not until(lambda: seen("in the background again") >= n, 10):
                return fail(f"window {n} did not close")
            if n == 1 and not until(lambda: seen("AGAIN: probe "), 15):
                return fail("the app's look at GL did not end")
        if not seen("drawing with OpenGL ES"):
            return fail("the windows were not drawn with OpenGL ES, which this test is for")
        sys.stdout.write(f"OK: {WINDOWS} windows of one process, each drawn with OpenGL ES\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        for proc in (app, broker, weston):
            if proc is not None and proc.poll() is None:
                try:
                    os.killpg(proc.pid, 15)
                    proc.wait(timeout=10)
                except (OSError, subprocess.TimeoutExpired):
                    proc.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
