# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/touch_mode/Main.java; the Weston
# helpers of run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# Touch mode is on at the start, off after a key that moves the focus, and on again after a
# touch, and the window's views are told of each change. a4l never set it: every window said
# it was worked with keys. A Compose screen then gives the focus to whatever is tapped, and
# the Play Store's search field on a PinePhone Pro never took the focus, so no keyboard came.
#
# The fixture logs the mode at the start and at each change, and whether a Button, which
# takes the focus only outside touch mode, has it. The test sends Tab and then a tap.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston with its kiosk shell, and a
# render node. Exits 77 (skip) where any of these is missing.
#
# Usage: run_touch_mode_test.py <a4l> <android.jar>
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
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_touch_mode_test.py <a4l> <android.jar>\n")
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
    work = tempfile.mkdtemp(prefix="a4l-touch-mode-")
    weston = app = None
    out = ""
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "touch_mode/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        package = "com.acl.touchmode"
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=package, launcher=f"{package}.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "touchmode.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_IDLE_GATE="0",
                   # Tab (xkb keysym) 2 s in, then a tap under the Button 2 s later.
                   ACL_TEST_MS="1", ACL_TEST_KEYS="65289", ACL_TEST_KEYS_AT="2000",
                   ACL_TEST_TAP="300,700,4000",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                "--verify=off", "--present"], env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                               errors="replace", start_new_session=True)
        deadline = time.monotonic() + 90
        lines = []
        for line in app.stdout:
            lines.append(line)
            if "TOUCHMODE: done" in line or time.monotonic() > deadline:
                break
        out = "".join(lines)
        if app.poll() == 77:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])

        def fail(why):
            own = "".join(line for line in lines if "TOUCHMODE:" in line)
            sys.stderr.write(f"FAIL: {why}\nThe fixture's log:\n{own}\n{out[-6000:]}\n")
            return 1

        if "TOUCHMODE: start=true button takes focus=false" not in out:
            return fail("the app did not start in touch mode")
        if "TOUCHMODE: changed=false view says false" not in out:
            return fail("a key that moves the focus did not leave touch mode")
        if "TOUCHMODE: key mode: button takes focus=true" not in out:
            return fail("outside touch mode the Button did not take the focus")
        if "TOUCHMODE: changed=true view says true" not in out:
            return fail("a touch did not enter touch mode")
        if "TOUCHMODE: after touch: buttonFocused=false" not in out:
            return fail("the Button kept the focus when touch mode was entered")
        sys.stdout.write("OK: touch mode is on at the start, off at a key, on at a touch\n")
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
