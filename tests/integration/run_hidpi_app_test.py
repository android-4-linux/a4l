# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/view_resize/Main.java and the sway
# and screenshot helpers of run_view_resize_test.py. No GPL-3.0 sources.
#
# A View-tree app on a scaled output: a headless sway with one 1280x800 output, scaled to
# 1.5 and then to 2, and at 1.5 once more under --split, where the broker draws the app
# process's frames. The fixture fills its window with one color and draws a 40-pixel square
# of another in each corner. The test asserts, at each scale:
#   - a4l read the output's scale as the compositor has it, 1.50 at 150%, from the output's
#     logical size; wl_output says 2 there, the scale rounded up;
#   - the app was told the density of that scale (240, 320 dpi), a display of the mode's
#     1280x800 pixels, and a screen in dp of the output's logical size;
#   - the app's view stayed 1280 pixels wide when the compositor sized the window in its
#     own units (853 or 640 of them);
#   - with grim installed, a screenshot of the output has the window's corner square 40
#     pixels wide: one of the app's pixels to each of the screen's.
# a4l used to take wl_output's integer scale for the density and draw one pixel for each
# unit of the window: at 150% it told the app 320 dpi, and laid the app's view out at
# 853x437 pixels when the compositor sized the window 853x533 of its units.
#
# Not tested: input. Headless sway has no pointer or touch device to drive. The shm
# presenter's own scaling is wm-present-hidpi's (run_hidpi_test.py).
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, bubblewrap, sway and the GPU
# present path. Exits 77 (skip) where any is missing.
#
# ACL_TEST_HIDPI_KEEP=<dir> keeps the APK, the runs' logs and the screenshots there.
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

from run_view_resize_test import (CORNER, FILL, REFILL, first, near, screenshot, skip,
                                  start_sway)

SKIP = 77
# (sway's scale, a4l's scale as it logs it, dpi, the screen in dp, a4l's own arguments)
SCALES = [("1.5", "1.50", 240, "853x533", []), ("2", "2.00", 320, "640x400", []),
          ("1.5", "1.50", 240, "853x533", ["--split"])]


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_hidpi_app_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    if not android_jar or not os.path.isfile(android_jar):
        return skip("no staged android.jar")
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
    if not shutil.which("sway") or not shutil.which("swaymsg"):
        return skip("sway is not installed")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    sys.path.insert(0, fixtures)
    from make_axml import build_axml  # noqa: E402

    keep = os.environ.get("ACL_TEST_HIDPI_KEEP", "")
    work = tempfile.mkdtemp(prefix="a4l-hidpi-")
    try:
        app, cls, dexdir = (os.path.join(work, d) for d in ("app", "cls", "dex"))
        for d in (app, cls, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "view_resize/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), app])
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.viewresize",
                                launcher="com.acl.viewresize.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "hidpi.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(app, "AndroidManifest.xml"), os.path.join(app, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])
        if keep:
            os.makedirs(keep, exist_ok=True)
            shutil.copy(apk, keep)

        summary = []
        for sway_scale, said, dpi, dp, args in SCALES:
            tag = sway_scale + "".join(args)
            os.makedirs(os.path.join(work, tag))
            sway, display, ipc = start_sway(runtime_dir, os.path.join(work, tag))
            if sway is None:
                return skip(display)
            try:
                err, note = one_scale(acl, src_root, apk, work, keep, display, ipc,
                                      sway_scale, said, dpi, dp, args, tag)
            finally:
                try:
                    os.killpg(sway.pid, 15)
                    sway.wait(timeout=10)
                except (OSError, subprocess.TimeoutExpired):
                    sway.kill()
            if err == SKIP and args:
                summary.append(f"{tag}: not run ({note})")
                continue
            if err == SKIP:
                return skip(note)
            if err:
                sys.stderr.write(f"FAIL: at scale {tag}: {err}\n{note[-5000:]}\n")
                return 1
            summary.append(f"{tag}: {note}")
        # A driver that draws no more than 1024 pixels: the window is drawn at 0.8 and fills
        # the output all the same.
        os.makedirs(os.path.join(work, "limit"))
        sway, display, ipc = start_sway(runtime_dir, os.path.join(work, "limit"))
        if sway is None:
            return skip(display)
        try:
            err, note = one_scale(acl, src_root, apk, work, keep, display, ipc,
                                  "1", "0.80", 128, "1280x800", [], "limit", limit=1024)
        finally:
            try:
                os.killpg(sway.pid, 15)
                sway.wait(timeout=10)
            except (OSError, subprocess.TimeoutExpired):
                sway.kill()
        if err == SKIP:
            return skip(note)
        if err:
            sys.stderr.write(f"FAIL: over the largest window: {err}\n{note[-6000:]}\n")
            return 1
        summary.append(f"no more than 1024 pixels: {note}")
        # The output's scale changed while the app is up: 1 to 1.5.
        os.makedirs(os.path.join(work, "moved"))
        sway, display, ipc = start_sway(runtime_dir, os.path.join(work, "moved"))
        if sway is None:
            return skip(display)
        try:
            err, note = one_scale(acl, src_root, apk, work, keep, display, ipc,
                                  "1", "1.00", 160, "1280x800", [], "moved", then="1.5")
        finally:
            try:
                os.killpg(sway.pid, 15)
                sway.wait(timeout=10)
            except (OSError, subprocess.TimeoutExpired):
                sway.kill()
        if err == SKIP:
            return skip(note)
        if err:
            sys.stderr.write(f"FAIL: scale changed while up: {err}\n{note[-6000:]}\n")
            return 1
        summary.append(f"1 then 1.5 while up: {note}")
        sys.stdout.write("OK: " + "; ".join(summary) + "\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        shutil.rmtree(work, ignore_errors=True)


def one_scale(acl, src_root, apk, work, keep, display, ipc, sway_scale, said, dpi, dp,
              args, tag, then=None, limit=0):
    """(None, summary), or (what was wrong, the run's output), or (SKIP, why).

    `then`: a scale to give the output once the app's view has its size. The app is to
    be told the density of that scale, with its screen in dp of the output's new logical
    size, and its view is to stay as many pixels wide.
    `limit`: the most pixels a window may have, 1024 of the output's 1280.
    """
    wide, high = (limit, 640) if limit else (1280, 800)
    msg = [shutil.which("swaymsg"), "-s", ipc]
    subprocess.run(msg + ["output", "HEADLESS-1", "scale", sway_scale], capture_output=True,
                   check=True)
    env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
               ACL_PRESENT_GPU="1",
               XDG_CACHE_HOME=os.path.join(work, tag, "cache"),
               XDG_DATA_HOME=os.path.join(work, tag, "data"))
    if limit:
        env["ACL_GL_MAX_WINDOW"] = str(limit)
    p = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                          "--present"] + args, env=env, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, text=True)
    lines, state = [], {"at": None}

    def shoot():
        # The view has its size and a frame or two have been shown.
        time.sleep(1.5)
        path = os.path.join(work, tag, "shot.ppm")
        state["at"] = screenshot(display, path)
        if keep and os.path.isfile(path):
            shutil.copy(path, os.path.join(keep, f"shot-{tag}.ppm"))

    guard = threading.Timer(120, p.kill)
    guard.start()
    shooter = None
    try:
        for line in p.stdout:
            lines.append(line)
            if shooter is None and "VR: size" in line:
                if then is not None:
                    subprocess.run(msg + ["output", "HEADLESS-1", "scale", then],
                                   capture_output=True, check=True)
                shooter = threading.Thread(target=shoot)
                shooter.start()
        p.wait()
    finally:
        guard.cancel()
    if shooter is not None:
        shooter.join()
    out = "".join(lines)
    if keep:
        with open(os.path.join(keep, f"run-{tag}.log"), "w") as fh:
            fh.write(out)
    if "needs the GPU present path" in out or "CreateWayland failed" in out:
        return SKIP, "no GPU present path here"
    if args and ("confinement is not available" in out or "cannot confine" in out):
        return SKIP, "the app process cannot be confined here"
    if f"display from wl_output: {wide}x{high} scale {said} ({dpi} dpi)" not in out:
        return f"a4l did not read the output's scale as {said} ({dpi} dpi)", out
    if then is not None:
        # 1280x800 pixels at 1.5 is 853x533 of the compositor's units, and 240 dpi.
        if "dmabuf present: scale 1.00 -> 1.50" not in out:
            return "the presenter did not take the output's new scale", out
        if "display scale now 1.50 (240 dpi)" not in out:
            return "a4l did not set the density of the new scale", out
        if "VR: density now 240 / 240" not in out:
            return "the app was not told 240 dpi, in its callback and its resources", out
        if not re.search(r"VR: activity onConfigurationChanged 853x533 resources 853x533 "
                         r"metrics 1280x(799|800)\b", out):
            return "the app was not told an 853x533 dp screen of 1280 pixels across", out
        sizes = [(int(w), int(h)) for w, h in re.findall(r"VR: size (\d+)x(\d+)", out)]
        if not sizes or any(w != 1280 for w, _ in sizes):
            return f"the app's view was laid out at {sizes}, not 1280 pixels wide", out
        return None, "160 then 240 dpi, 853x533 dp, view 1280 pixels wide throughout"
    if f"dmabuf present: drawn at scale {said}" not in out and said != "1.00":
        return f"the window was not drawn at scale {said}", out
    if not re.search(rf"VR: created resources {dp} metrics {wide}x{high} density {dpi}\b", out):
        return f"the app was not told a {dp} dp screen of {wide}x{high} pixels at {dpi} dpi", out
    sizes = [(int(w), int(h)) for w, h in re.findall(r"VR: size (\d+)x(\d+)", out)]
    if not sizes:
        return "the app's view never got a size", out
    if any(w != wide for w, _ in sizes):
        return f"the app's view was laid out at {sizes}, not {wide} pixels wide", out
    note = f"{dpi} dpi, view {sizes[-1][0]}x{sizes[-1][1]}"
    at = state["at"]
    if at is None:
        return None, note + ", no screenshot (grim not installed)"
    # The output is 1280x800 pixels (799 at 1.5, as sway rounds), the window fills it, and
    # its bottom-right corner square is 40 of the app's pixels.
    h = 799 if sway_scale == "1.5" else 800
    if limit:  # 40 pixels of the app's are 50 on the output
        inside, outside = at(1279 - 45, h - 1 - 45), at(1279 - 55, h - 1 - 55)
        if not near(inside, CORNER) or (not near(outside, FILL) and not near(outside, REFILL)):
            return f"the corner square is not 50 pixels: {inside} inside, {outside} outside", out
        return None, note + ", corner square 50 pixels on screen"
    inside, outside = at(1279 - 35, h - 1 - 35), at(1279 - 45, h - 1 - 45)
    if not near(inside, CORNER):
        return f"35 pixels in from the corner is {inside}, not the corner color", out
    # The fixture fills its view with another color 0.8 s after a resize, if there is one.
    if not near(outside, FILL) and not near(outside, REFILL):
        return (f"45 pixels in from the corner is {outside}, not the fill: the square is "
                "larger than 40 pixels"), out
    return None, note + ", corner square 40 pixels on screen"


if __name__ == "__main__":
    raise SystemExit(main())
