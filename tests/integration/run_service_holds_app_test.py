# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/service_holds_app/Main.java; the Weston
# helpers of run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# The app's only Activity starts a Service and finishes; the Service opens a screen a moment
# later. Android keeps a process while a Service it started runs. a4l ended the app when its
# last Activity finished: Zoom closed right after a meeting link started its ConfService.
#
# The app must live on with no Activity, show the Service's screen, and end by itself once the
# screen has finished and the Service has stopped.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston with its kiosk shell, and a
# render node. Exits 77 (skip) where any of these is missing.
#
# Usage: run_service_holds_app_test.py <a4l> <android.jar>

import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_gl_surfaceview_test import first, start_weston
from run_video_plane_test import skip

PACKAGE = "com.acl.hold"


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_service_holds_app_test.py <a4l> <android.jar>\n")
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
    work = tempfile.mkdtemp(prefix="a4l-service-hold-")
    weston = app = None
    lines = []
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "service_holds_app/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(
                utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main",
                activities=[(f"{PACKAGE}.Main$Back", None)],
                services=[(f"{PACKAGE}.Main$Hold", [])]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "hold.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                "--verify=off", "--present"], env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                               errors="replace", start_new_session=True)
        deadline = time.monotonic() + 60
        for line in app.stdout:
            lines.append(line)
            if "-> exit" in line:
                break
            if time.monotonic() > deadline:
                break
        try:
            rc = app.wait(timeout=15)
        except subprocess.TimeoutExpired:
            rc = None
        out = "".join(lines)
        if rc == 77:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])

        def fail(why):
            own = "".join(line for line in lines if "HOLD:" in line)
            sys.stderr.write(f"FAIL: {why}\nThe fixture's log:\n{own}\n{out[-6000:]}\n")
            return 1

        own = [line.split("HOLD: ", 1)[1].strip() for line in lines if "HOLD: " in line]
        want = ["main onCreate", "hold started", "main onDestroy", "back onResume",
                "back finishing", "hold stopping", "hold onDestroy"]
        got = [w for w in own if w in want]
        if got != want:
            return fail(f"the fixture logged {got}, not {want}")
        held = [line for line in lines if "a started service keeps the app running" in line]
        if len(held) != 2:
            return fail(f"the app was held {len(held)} times, not twice (after Main and Back)")
        if not any("task empty and no started service -> exit" in line for line in lines):
            return fail("the app did not end once the Service stopped")
        if rc != 0:
            return fail(f"the app did not exit by itself with 0 (rc {rc})")
        sys.stdout.write("OK: a started Service kept the app with no Activity, its screen was "
                         "shown, and the app ended when the Service stopped\n")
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
