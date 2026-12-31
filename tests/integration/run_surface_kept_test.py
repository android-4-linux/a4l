# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/surface_kept/Main.java; the Weston
# helpers of run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# A SurfaceView keeps its surface when it is laid out again by a container that lays its
# children out itself, as Jetpack Compose does. SurfaceView has a pre-draw listener of its
# own, which finds no window surface under a4l and tells the app its surface is gone. a4l
# took it off the window only after a layout of the window's own, so that listener stayed:
# the surface went at the next resize and did not come back. Prime Video played sound with
# no picture.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston with its kiosk shell
# and a render node. Exits 77 (skip) where any of these is missing.
#
# Usage: run_surface_kept_test.py <a4l> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import threading

from run_gl_surfaceview_test import first, start_weston
from run_video_plane_test import skip

WANT = [
    f"{name} {line}" for name in ("engine", "video") for line in (
        "shown: created 1 destroyed 0 size 640x360",
        "resized: created 1 destroyed 0 size 560x315 valid true",
        "removed: created 1 destroyed 1")
] + ["done"]


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_surface_kept_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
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
    work = tempfile.mkdtemp(prefix="a4l-kept-")
    weston = app = None
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "surface_kept/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.kept",
                                launcher="com.acl.kept.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "kept.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                "--verify=off", "--present"], env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                               errors="replace", start_new_session=True)
        lines = []
        done = threading.Event()

        def read():
            for line in app.stdout:
                lines.append(line)
                if "KEPT: done" in line:
                    done.set()
            done.set()

        threading.Thread(target=read, daemon=True).start()
        done.wait(50)
        out = "".join(lines)
        if app.poll() == 77:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        got = [line.split("KEPT: ", 1)[1].strip() for line in lines if "KEPT: " in line]
        if got != WANT:
            sys.stderr.write("FAIL: the app saw\n  " + "\n  ".join(got) + "\nnot\n  "
                             + "\n  ".join(WANT) + f"\n{out[-5000:]}\n")
            return 1
        sys.stdout.write("OK: a SurfaceView keeps its surface through a layout its container "
                         "does itself, and loses it when it is taken out\n")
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
