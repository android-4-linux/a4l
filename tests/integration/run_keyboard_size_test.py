# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/keyboard_size/Main.java. No GPL-3.0
# sources.
#
# The window gets its full size back when the keyboard goes. KWin makes a phone's window
# smaller for its on-screen keyboard, and larger again when the text input is disabled, if it
# is smaller by then. Google Meet shows and hides the keyboard while its main thread is busy:
# a4l disabled the text input before it took up the smaller size, drew that size after, and
# kept it.
#
# The app's configuration keeps its size meanwhile, as on Android: Google Meet hides the
# keyboard when it changes. Where the window stays small after the keyboard, that is its size,
# and the app is told.
#
# keyboard_compositor (tests/integration) plays KWin's part. The fixture shows and hides the
# keyboard at leisure, then with 300 ms of work in between. Each time the window must be at its
# full size after.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain and a render node. Exits 77 (skip)
# where any of these is missing.
#
# With "miss" the compositor does nothing about the first request for the keyboard: a4l asks
# once more by itself, and the keyboard is there all the same. A tap on the field while the
# keyboard is wanted asks for it too, and does not take down one that is up.
#
# Usage: run_keyboard_size_test.py <a4l> <android.jar> <keyboard_compositor> [miss]
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

from run_gl_surfaceview_test import first
from run_video_plane_test import skip


def main() -> int:
    miss = sys.argv[4:] == ["miss"]
    if len(sys.argv) != 4 and not miss:
        sys.stderr.write("usage: run_keyboard_size_test.py <a4l> <android.jar> <compositor> "
                         "[miss]\n")
        return 2
    acl, android_jar, compositor = sys.argv[1:4]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    if not os.path.isfile(android_jar):
        return skip("no staged android.jar")
    if not glob.glob("/dev/dri/renderD*"):
        return skip("no render node")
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
    work = tempfile.mkdtemp(prefix="a4l-kbsize-")
    comp = app = None
    out = ""
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "keyboard_size/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        package = "com.acl.keyboardsize"
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=package, launcher=f"{package}.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "keyboardsize.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        # A runtime directory of its own: the compositor's socket is the only one in it.
        run_dir = os.path.join(work, "run")
        os.makedirs(run_dir, mode=0o700)
        comp_log = os.path.join(work, "compositor.log")
        with open(comp_log, "wb") as log:
            comp = subprocess.Popen([compositor, "a4l-keyboard"] + sys.argv[4:], stdout=log, stderr=log,
                                    env=dict(os.environ, XDG_RUNTIME_DIR=run_dir),
                                    start_new_session=True)
        for _ in range(50):
            if os.path.exists(os.path.join(run_dir, "a4l-keyboard")):
                break
            time.sleep(0.1)
        else:
            sys.stderr.write("FAIL: the compositor did not start\n")
            return 1
        env = dict(os.environ, WAYLAND_DISPLAY="a4l-keyboard", XDG_RUNTIME_DIR=run_dir,
                   ACL_RUN_TIMEOUT="60",
                   ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_IDLE_GATE="0",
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
            if "KBSIZE: done" in line or time.monotonic() > deadline:
                break
        out = "".join(lines)
        if app.poll() == 77:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])

        with open(comp_log, encoding="utf-8", errors="replace") as fh:
            seen = fh.read()

        def fail(why):
            own = "".join(line for line in lines if "KBSIZE:" in line or "keyboard:" in line)
            sys.stderr.write(f"FAIL: {why}\nThe fixture's log:\n{own}\nThe compositor's:\n"
                             f"{seen}\n{out[-4000:]}\n")
            return 1

        said = re.findall(r"KBSIZE: ([a-z ]+), view (\d+), metrics (\d+), told (\d+)", out)
        views = {what: view for what, view, _, _ in said}
        metrics = {what: size for what, _, size, _ in said}
        told = {what: int(times) for what, _, _, times in said}
        if "done" not in views:
            return fail("the fixture did not finish")
        full = views["before"]
        if miss != ("keyboard request missed" in seen):
            return fail("the compositor was to miss one request, or none: the test is off")
        if miss and seen.count("keyboard up") != 3:
            return fail("the keyboard did not come after a request that was missed")
        # Three times up and away, and the one a4l takes back after a missed request.
        if seen.count("keyboard away") != 3 + miss:
            return fail("the keyboard was taken down in between")
        if "panel asked for again" not in seen and "panel asked for, version" in seen:
            return fail("a tap on the field did not ask for the keyboard")
        if int(views["up"]) >= int(full) or seen.count("configure 350") != 3:
            return fail("the window did not get smaller for the keyboard: the test is off")
        # A compositor with version 2 of the protocol has a request for the panel too.
        if "panel not asked for" in seen:
            return fail("a field wanted the keyboard, and its panel was not asked for")
        if views["away"] != full:
            return fail("the window stayed small after the keyboard")
        if views["after busy"] != full:
            return fail("the window stayed small after an app showed and hid the keyboard "
                        "with its main thread busy")
        if told["after busy"] != told["before"]:
            return fail("the keyboard changed the app's configuration")
        if metrics["up"] != metrics["before"]:
            return fail("the keyboard changed the display's size")
        if told["small"] != told["before"] + 1 or metrics["small"] == metrics["before"]:
            return fail("the app was not told once of a window that stayed small")
        sys.stdout.write("OK: the window got its full size back each time, and the app was told "
                         "of a new size only\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        for proc in (app, comp):
            if proc is not None and proc.poll() is None:
                try:
                    os.killpg(proc.pid, 15)
                    proc.wait(timeout=10)
                except (OSError, subprocess.TimeoutExpired):
                    proc.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
