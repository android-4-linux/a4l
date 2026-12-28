# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/two_surfaces/Main.java; the Weston
# helpers of run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# Two SurfaceViews on one screen, each drawn into with GL: a video call's, the other side's
# picture over the window and the camera's own in a corner over it. a4l gave a window one such
# view, the first, so the camera's had no surface. The app sets its GL up before it has a view,
# on EGL14's default display, and that display could make no window where Mesa's default
# platform does not come up (EGL_PLATFORM=x11 with no X server here, as on a phone).
#
# The fixture's remote view is green, the camera's yellow over magenta, with a red bar over the
# one and a white bar over the other. The test starts a headless Weston with its kiosk shell,
# runs the fixture with --present and reads three screenshots: both pictures, the remote's alone
# once the camera's view is hidden, and both again.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston with its kiosk shell and
# weston-screenshooter, and a render node. Exits 77 (skip) where any of these is missing.
#
# Usage: run_two_surfaces_test.py <a4l> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time

from run_gl_surfaceview_test import H, TOLERANCE, W, first, shot, start_weston
from run_video_plane_test import skip

THEME_NO_TITLE_BAR = 0x01030006  # android.R.style.Theme_NoTitleBar

GREEN, YELLOW, MAGENTA = (0x20, 0xC0, 0x20), (0xE0, 0xC0, 0x20), (0xC0, 0x20, 0xC0)
RED, WHITE = (0xC0, 0x20, 0x20), (0xFF, 0xFF, 0xFF)

# The camera's view is 240x160 in the top right corner; the bars are 60 and 20 high.
REMOTE = {
    "the remote picture, left": ((100, H // 2), GREEN),
    "the remote picture, middle": ((W // 2, H // 2), GREEN),
    "the bar over the remote picture": ((W // 2, H - 30), RED),
}
BOTH = dict(REMOTE, **{
    "the camera's picture, upper half": ((W - 120, 40), YELLOW),
    "the camera's picture, lower half": ((W - 120, 110), MAGENTA),
    "the bar over the camera's picture": ((W - 120, 150), WHITE),
    "the remote picture under the camera's": ((W - 120, 200), GREEN),
})
ALONE = dict(REMOTE, **{
    "the remote picture where the camera's was": ((W - 120, 40), GREEN),
})


def mismatches(image, want_all):
    if image is None:
        return ["no screenshot"]
    w, h, px = image
    if (w, h) != (W, H):
        return [f"the screen is {w}x{h}, not {W}x{H}"]
    wrong = []
    for name, ((x, y), want) in want_all.items():
        got = tuple(px[(y * w + x) * 3:(y * w + x) * 3 + 3])
        if any(abs(g - c) > TOLERANCE for g, c in zip(got, want)):
            wrong.append(f"{name} at {x},{y} is {got}, not {want}")
    return wrong


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_two_surfaces_test.py <a4l> <android.jar>\n")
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
    work = tempfile.mkdtemp(prefix="a4l-twosurf-")
    weston = app = None
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "two_surfaces/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(
                utf8=True, package="com.acl.twosurf", launcher="com.acl.twosurf.Main",
                activities=[("com.acl.twosurf.Main$Call", THEME_NO_TITLE_BAR)]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "twosurf.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"), EGL_PLATFORM="x11")
        env.pop("DISPLAY", None)
        app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                "--verify=off", "--present"], env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                               errors="replace", start_new_session=True)
        lines = []

        def read():
            for line in app.stdout:
                lines.append(line)

        reader = threading.Thread(target=read, daemon=True)
        reader.start()

        def said(what, seconds):
            deadline = time.monotonic() + seconds
            while time.monotonic() < deadline:
                out = "".join(lines)
                if f"TWOSURF: {what}" in out:
                    return True
                if "FAILED at" in out or not reader.is_alive():
                    return False
                time.sleep(0.05)
            return False

        for what, seconds, want in (("both drawn", 50, BOTH), ("camera hidden", 10, ALONE),
                                    ("camera shown again", 10, BOTH)):
            if not said(what, seconds):
                out = "".join(lines)
                if app.poll() == 77:
                    return skip("run-apk.sh (vendored framework not built)", out[-2000:])
                sys.stderr.write(f"FAIL: the app did not say '{what}'\n{out[-6000:]}\n")
                return 1
            wrong = ["no screenshot"]
            deadline = time.monotonic() + 3
            while wrong and time.monotonic() < deadline:
                time.sleep(0.3)
                wrong = mismatches(shot(display, work), want)
            if wrong:
                sys.stderr.write(f"FAIL ({what}): " + "; ".join(wrong)
                                 + "\n" + "".join(lines)[-5000:] + "\n")
                return 1
        sys.stdout.write("OK: both views of a call show their pictures, the camera's over the "
                         "remote's, and the camera's goes and comes back\n")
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
