# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/dialog_keys/Main.java; the Weston
# helpers of run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# The keyboard goes to a Dialog over the Activity, as Android gives keys to the focused
# window. a4l sent taps to the Dialog but keys and typed text to the Activity under it: the
# text field of Waze's date dialog took no typing, and Back closed the screen behind it.
#
# The fixture's Activity shows a Dialog whose text field has the focus. a4l's synthetic keys
# (ACL_TEST_KEYS) type 1, 2 and 3 and then press Escape, which a4l gives as Back. The field must
# read "123", Back must cancel the dialog, and the Activity must stay.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston with its kiosk shell, and a
# render node. Exits 77 (skip) where any of these is missing.
#
# Usage: run_dialog_keys_test.py <a4l> <android.jar>
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

from run_gl_surfaceview_test import first, start_weston
from run_video_plane_test import skip

# 1, 2, 3, then Escape (xkb keysyms), at the 200th frame drawn.
KEYS = "49,50,51,65307"
TYPED = "123"
# Then, at the 400th frame, a finger's swipe in from the left edge: the back gesture of a
# touchscreen with no back key. With the dialog gone it finishes the Activity.
SWIPE = "5,200,300,200,400"


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_dialog_keys_test.py <a4l> <android.jar>\n")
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
    work = tempfile.mkdtemp(prefix="a4l-dialog-keys-")
    weston = app = None
    out = ""
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "dialog_keys/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        package = "com.acl.dialogkeys"
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=package, launcher=f"{package}.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "dialogkeys.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        # The idle gate off: a still screen keeps counting frames, so the keys come.
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_IDLE_GATE="0", ACL_TEST_KEYS=KEYS,
                   ACL_TEST_DRAG=SWIPE, ACL_TEST_DRAG_FINGER="1",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                "--verify=off", "--present"], env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                               errors="replace", start_new_session=True)
        deadline = time.monotonic() + 90
        lines = []
        cancelled_at = None
        for line in app.stdout:
            lines.append(line)
            if "DIALOGKEYS: dialog cancelled" in line and cancelled_at is None:
                cancelled_at = time.monotonic()
            # On to the swipe, which comes some three seconds after the cancel, and the
            # finish it brings.
            if "DIALOGKEYS: activity finishing" in line:
                break
            if time.monotonic() > deadline:
                break
        out = "".join(lines)
        if app.poll() == 77:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])

        def fail(why):
            own = "".join(line for line in lines if "DIALOGKEYS:" in line)
            sys.stderr.write(f"FAIL: {why}\nThe fixture's log:\n{own}\n{out[-6000:]}\n")
            return 1

        if "DIALOGKEYS: dialog shown, field focused=true" not in out:
            return fail("the dialog was not shown with its field focused")
        if "input: synthetic KEYS" not in out:
            return fail("a4l did not send the keys")
        if f'DIALOGKEYS: field is "{TYPED}"' not in out:
            return fail(f'the dialog\'s field never read "{TYPED}": the keys went elsewhere')
        if f'DIALOGKEYS: dialog cancelled, field "{TYPED}"' not in out:
            return fail("Back did not cancel the dialog")
        swipe = out.find("input: a swipe in from the edge: back")
        finishing = out.find("DIALOGKEYS: activity finishing")
        if swipe < 0:
            return fail("the swipe in from the edge was not taken as Back")
        if 0 <= finishing < swipe:
            return fail("Back finished the Activity under the dialog")
        if finishing < 0:
            return fail("the swipe's Back did not finish the Activity")
        if "input: synthetic DRAG down" not in out or \
                re.search(r"input: pointer action=\d \([0-9.]+,200", out[:finishing]):
            return fail("the app was given the swipe's touch")
        sys.stdout.write(f"OK: the dialog's field took \"{TYPED}\", Back cancelled the "
                         "dialog and left the Activity, and a swipe in from the edge "
                         "finished it\n")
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
