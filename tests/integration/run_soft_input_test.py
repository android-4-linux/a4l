# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/soft_input/Main.java; the Weston
# helpers of run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# An app's own request for the keyboard reaches a4l. InputMethodManager acts on showSoftInput,
# hideSoftInputFromWindow and restartInput only for the view it "serves", which Android's
# ViewRootImpl names on each focus change. a4l named none, so every such call was dropped
# ("Ignoring showSoftInput() as view=... is not served"): the Play Store's search page, which
# gives its field the focus after the tap that opened it, got no keyboard.
#
# The fixture gives a field the focus from a timer, with no touch, and asks for the keyboard.
# showSoftInput must answer true once the field has the focus (and false before), a4l must
# take the request, restartInput must do no harm, and hideSoftInputFromWindow must hide it.
# When the field turns to phone numbers and back, a4l must hear of both: the button for that in
# Google Meet left the keyboard as it was.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston with its kiosk shell, and a
# render node. Exits 77 (skip) where any of these is missing.
#
# Usage: run_soft_input_test.py <a4l> <android.jar>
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
        sys.stderr.write("usage: run_soft_input_test.py <a4l> <android.jar>\n")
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
    work = tempfile.mkdtemp(prefix="a4l-soft-input-")
    weston = app = None
    out = ""
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "soft_input/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        package = "com.acl.softinput"
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=package, launcher=f"{package}.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "softinput.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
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
            if "SOFTINPUT: done" in line or time.monotonic() > deadline:
                break
        out = "".join(lines)
        if app.poll() == 77:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])

        def fail(why):
            own = "".join(line for line in lines if "SOFTINPUT:" in line)
            sys.stderr.write(f"FAIL: {why}\nThe fixture's log:\n{own}\n{out[-6000:]}\n")
            return 1

        if "SOFTINPUT: one manager=true" not in out:
            return fail("the app was given a new InputMethodManager for each request")
        if "SOFTINPUT: before focus: show=false" not in out:
            return fail("showSoftInput was taken for a view without the focus")
        if "SOFTINPUT: field focused=true" not in out:
            return fail("the field did not take the focus")
        if "SOFTINPUT: show=true" not in out:
            return fail("showSoftInput for the focused field was dropped")
        show = out.find(" keyboard: show")
        hide = out.find(" keyboard: hide")
        if show < 0:
            return fail("a4l was not asked to show the keyboard")
        if "SOFTINPUT: restarted" not in out or "FATAL EXCEPTION" in out \
                or "startInputOrWindowGainedFocus must not return" in out:
            return fail("restartInput failed")
        # The field changes what it takes with the keyboard up: a number pad, then letters.
        phone = out.find(" keyboard: for input type 0x3")
        if phone < 0 or out.find(" keyboard: for input type 0x1", phone) < 0:
            return fail("the keyboard was not told what the field takes")
        if "SOFTINPUT: hide=true" not in out or hide < show:
            return fail("hideSoftInputFromWindow did not hide the keyboard")
        # Asked through the insets controller, as Compose asks: a4l looks at the focused
        # view, which is the field. Then the focus leaves the field with no touch.
        asked = out.find("SOFTINPUT: insets show")
        again = out.find(" keyboard: show", max(asked, 0))
        left = out.find("SOFTINPUT: focus left the field=true")
        if asked < 0 or again < 0:
            return fail("a request through the insets controller brought no keyboard")
        if left < 0 or out.find(" keyboard: hide", left) < 0:
            return fail("the keyboard stayed when the focus left the field")
        quiet = out.find("SOFTINPUT: quiet field focused=true")
        if quiet < 0 or out.find(" keyboard: show", quiet) >= 0:
            return fail("a field with setShowSoftInputOnFocus(false) brought the keyboard")
        sys.stdout.write("OK: showSoftInput for the focused field reached a4l, and "
                         "hideSoftInputFromWindow hid the keyboard\n")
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
