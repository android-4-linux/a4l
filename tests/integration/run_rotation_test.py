#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/rotation/Main.java. No GPL-3.0
# sources.
#
# An app that asks for landscape on an upright screen.
#
# A headless sway is given one 600x1000 output and the fixture app is made fullscreen on
# it. The app asks for landscape, then reverse landscape, then portrait. The test asserts:
#   - a4l presented the picture turned 90 and told the app of a 1000x600 landscape screen;
#   - reverse landscape turned the picture to 270, at the same size;
#   - portrait put it back: 600x1000, not turned;
#   - getRequestedOrientation gave back what was asked for;
#   - with grim installed, a screenshot at each step has the app's left band where the
#     turn puts it: along the screen's top turned 90, along its bottom turned 270, and
#     down its left side upright.
# A window that does not fill its screen must be left as it is: the same app floating at
# 400x700 is not turned.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, bubblewrap and sway. Exits 77
# (skip) where any is missing.
#
# ACL_TEST_ROTATION_KEEP=<dir> keeps the APK, the runs' logs and the screenshots there.
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run_view_resize_test import first, near, screenshot, skip, start_sway  # noqa: E402

SKIP = 77
LEFT, REST = (0xE0, 0x20, 0x20), (0x20, 0xA0, 0x40)
W, H = 600, 1000


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_rotation_test.py <a4l> <android.jar>\n")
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

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    sys.path.insert(0, fixtures)
    from make_axml import build_axml  # noqa: E402

    keep = os.environ.get("ACL_TEST_ROTATION_KEEP", "")
    work = tempfile.mkdtemp(prefix="a4l-rotation-")
    sway = None
    try:
        app = os.path.join(work, "app")
        cls = os.path.join(work, "cls")
        dexdir = os.path.join(work, "dex")
        for d in (app, cls, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "rotation/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), app])
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.rotation",
                                launcher="com.acl.rotation.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "rotation.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(app, "AndroidManifest.xml"), os.path.join(app, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])
        if keep:
            os.makedirs(keep, exist_ok=True)
            shutil.copy(apk, keep)

        sway, display, ipc = start_sway(runtime_dir, work)
        if sway is None:
            return skip(display)
        msg = [shutil.which("swaymsg"), "-s", ipc]
        subprocess.run(msg + ["output", "HEADLESS-1", "resolution", f"{W}x{H}"],
                       capture_output=True)
        env = dict(os.environ)
        env.update(WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        env.pop("ACL_ROTATION", None)
        runner = [os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off", "--present"]

        def play(shape, tag):
            """Run the fixture; `shape` is the sway commands for its window once its view
            has a size. Returns (output, {step: pixel reader or None})."""
            p = subprocess.Popen(runner, env=env, stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, text=True, errors="replace")
            lines, shots, threads, asked = [], {}, [], False

            def place():
                for _ in range(40):
                    r = subprocess.run(msg + shape[0], capture_output=True, text=True)
                    if '"success": true' in r.stdout:
                        break
                    time.sleep(0.05)
                for cmd in shape[1:]:
                    subprocess.run(msg + cmd, capture_output=True)

            def shoot(step):
                time.sleep(0.8)
                shots[step] = screenshot(display, os.path.join(keep or work,
                                                               f"shot-{tag}-{step}.ppm"))

            deadline = time.time() + 120
            for line in p.stdout:
                lines.append(line)
                if not asked and "RT: size" in line:
                    asked = True
                    threading.Thread(target=place, daemon=True).start()
                for step in ("landscape", "reverse", "portrait"):
                    if f"RT: {step}" in line and step not in shots:
                        shots[step] = None
                        t = threading.Thread(target=shoot, args=(step,), daemon=True)
                        t.start()
                        threads.append(t)
                if time.time() > deadline:
                    p.kill()
                    break
            p.wait(timeout=30)
            for t in threads:
                t.join(timeout=10)
            out = "".join(lines)
            if keep:
                with open(os.path.join(keep, f"run-{tag}.log"), "w") as fh:
                    fh.write(out)
            return out, shots

        def fail(why, out):
            sys.stderr.write(f"FAIL: {why}\n{out[-6000:]}\n")
            return 1

        # 1. Fullscreen on the upright output.
        # Named by its app id: with no window yet, sway says a bare command succeeded.
        mine = '[app_id="com.acl.rotation"]'
        out, shots = play([[mine, "fullscreen", "enable"]], "full")
        if "needs the GPU present path" in out or "CreateWayland failed" in out:
            return skip("no GPU present path here", out[-2000:])
        if "RT: size" not in out:
            return fail("the app's view never got a size", out)
        if "RT: created, asked for 0" not in out:
            return fail("getRequestedOrientation did not give back landscape", out)
        if "picture turned 90 (was 0)" not in out:
            return fail("the picture was not turned for landscape", out)
        if f"View session: resized to {H}x{W}" not in out:
            return fail(f"the app was not given the turned size {H}x{W}", out)
        if not re.search(rf"RT: configuration {H}x{W} orientation 2", out):
            return fail("the app was not told of a landscape screen", out)
        if "RT: reverse, asked for 8" not in out:
            return fail("getRequestedOrientation did not give back reverse landscape", out)
        if "picture turned 270 (was 90)" not in out:
            return fail("the picture was not turned for reverse landscape", out)
        if "picture turned 0 (was 270)" not in out:
            return fail("the picture was not put back for portrait", out)
        if not re.search(rf"RT: configuration {W}x{H} orientation 1", out):
            return fail("the app was not told of the upright screen again", out)
        if "RT: done (back upright)" not in out:
            return fail("the fixture did not finish", out)
        pixels = "no screenshots (grim not installed)"
        if all(shots.get(s) is not None for s in ("landscape", "reverse", "portrait")):
            # The app's left band is a third of its width; its middle row is clear of any
            # title bar. Where the turn puts the band's middle and the rest's:
            want = {
                "landscape": ((W // 2, H // 6), (W // 2, 5 * H // 6)),
                "reverse": ((W // 2, 5 * H // 6), (W // 2, H // 6)),
                "portrait": ((W // 6, H // 2), (5 * W // 6, H // 2)),
            }
            for step, (band, rest) in want.items():
                at = shots[step]
                if not near(at(*band), LEFT):
                    return fail(f"{step}: the app's left band is not at {band}: "
                                f"{at(*band)}", out)
                if not near(at(*rest), REST):
                    return fail(f"{step}: the rest of the app is not at {rest}: "
                                f"{at(*rest)}", out)
            pixels = "the picture is where each turn puts it"

        # 2. Floating: the window's shape is the user's.
        out, _ = play([[mine, "floating", "enable"], ["resize", "set", "400", "700"],
                       ["move", "position", "0", "0"]], "float")
        if "RT: size" not in out:
            return fail("floating: the app's view never got a size", out)
        if "View session: resized to 400x700" not in out:
            return fail("floating: a4l did not take up the 400x700 window", out)
        if "picture turned" in out:
            return fail("floating: a window that does not fill its screen was turned", out)

        sys.stdout.write(f"OK: landscape, reverse landscape and back; {pixels}; a floating "
                         "window is not turned\n")
        return 0
    finally:
        if sway is not None:
            sway.kill()
            sway.wait()
        if not keep:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
