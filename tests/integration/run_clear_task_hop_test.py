# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/clear_task_hop/Main.java; the Weston
# helpers of run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# A screen started with FLAG_ACTIVITY_NEW_TASK | FLAG_ACTIVITY_CLEAR_TASK starts the app's home
# screen from its own onCreate and finishes. Android clears the task's earlier screens before
# it makes the new one, so the home screen, started while it was being made, is kept. a4l
# cleared the task once the new screen was up, home screen and all: with nothing left, it
# ended the app. Teams closed this way right after signing in.
#
# The fixture's first screen must be destroyed, the setup screen destroyed and never put on
# screen, and the home screen kept until it finishes itself ("home alive"). a4l also showed the
# setup screen, finished in its own onCreate, over the home screen; Teams was left on a blank
# window.
#
# With "own-task", the screen started with the flags is singleInstance, as the call screen of
# Conversations is. Android gives such a screen a task of its own and clears nothing else. a4l
# cleared the list it was started from, and a hang-up left an empty, black window.
#
# The home screen also asks for a screen capture, which a4l declines, and must get the answer.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston with its kiosk shell, and a
# render node. Exits 77 (skip) where any of these is missing.
#
# With "again", the screen is singleTop and on top, and starts itself. Android makes a new one.
# a4l gave the Intent to the one that was there; it finished, and the app was left with none.
#
# Usage: run_clear_task_hop_test.py <a4l> <android.jar> [own-task|again]

import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_gl_surfaceview_test import first, start_weston
from run_video_plane_test import skip

PACKAGE = "com.acl.clearhop"
# What the list, the call screen and the page log, in this order.
OWN_TASK = ["list onResume 1", "call onResume", "call onDestroy", "list onResume 2",
            "call onResume", "list onDestroy after 2", "page onResume", "call onResume",
            "call onDestroy"]
AGAIN = ["again 1 onCreate", "again 2 onCreate", "again 2 alive=true"]


def main() -> int:
    own_task = sys.argv[3:] == ["own-task"]
    again = sys.argv[3:] == ["again"]
    if len(sys.argv) != 3 and not own_task and not again:
        sys.stderr.write("usage: run_clear_task_hop_test.py <a4l> <android.jar> "
                         "[own-task|again]\n")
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
    work = tempfile.mkdtemp(prefix="a4l-clear-hop-")
    weston = app = None
    lines = []
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "clear_task_hop/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(
                utf8=True, package=PACKAGE,
                launcher=PACKAGE + (".Main$List" if own_task else
                                    ".Main$Again" if again else ".Main"),
                activities=[(f"{PACKAGE}.Main$Setup", None),
                            (f"{PACKAGE}.Main$Home", None),
                            (f"{PACKAGE}.Main$Call", None, {"launchMode": 3}),
                            (f"{PACKAGE}.Main$Page", None)]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "clearhop.apk")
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
            if "CLEARHOP: home onDestroy" in line or "task empty" in line:
                break
            if time.monotonic() > deadline:
                break
        out = "".join(lines)
        if app.poll() == 77:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])

        def fail(why):
            own = "".join(line for line in lines if "CLEARHOP:" in line)
            sys.stderr.write(f"FAIL: {why}\nThe fixture's log:\n{own}\n{out[-6000:]}\n")
            return 1

        own = [line.split("CLEARHOP: ", 1)[1].strip() for line in lines if "CLEARHOP: " in line]
        if own_task:
            # The page clears the list a turn later than it is resumed itself, or before.
            order = [line for line in own if line != "list onDestroy after 2"]
            if order != [w for w in OWN_TASK if w != "list onDestroy after 2"]:
                return fail(f"not {OWN_TASK}")
            if "list onDestroy after 2" not in own:
                return fail("the page did not clear the list")
            sys.stdout.write("OK: a singleInstance screen's clear-task start kept the list, "
                             "which came back after it\n")
            return 0
        if again:
            if own != AGAIN:
                return fail(f"not {AGAIN}")
            sys.stdout.write("OK: a singleTop screen started over itself with a cleared task was "
                             "made again\n")
            return 0
        for want in ("main onDestroy", "setup onDestroy", "home onResume", "home alive",
                     "capture answered request=5 canceled=true",
                     "task found=true activities=1 top=true", "home onDestroy after alive"):
            if want not in own:
                return fail(f"no \"{want}\"")
        if "home onDestroy before alive" in own:
            return fail("the home screen was cleared with the task")
        shown = [line.strip() for line in lines
                 if f"launchInternalActivity: {PACKAGE}.Main$Setup " in line
                 and ("presented" in line or "launched" in line)]
        if shown:
            return fail(f"the setup screen, finished in its onCreate, was put on screen: "
                        f"{shown[0]}")
        sys.stdout.write("OK: the clear-task screen's earlier screens were cleared and the home "
                         "screen it started was kept\n")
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
