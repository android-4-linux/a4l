#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/gl_fill/Main.java. No GPL-3.0
# sources.
#
# A window an app draws with its own EGL surface, resized after it has shown frames.
#
# The app's frames are attached by Mesa, so a4l says the surface's size (the viewport's
# destination, at a scale other than 1) and the window's geometry when it takes a new size.
# It did so only before the first frame: a game made fullscreen later kept the surface's
# old size, and its larger frames were scaled into it.
#
# A headless sway is given one 600x1000 output at scale 2 (300x500 units) with a 20-unit
# gap around its tile. The fixture app draws one color. Three seconds after its window
# appears, sway makes it fullscreen. The test asserts:
#   - the app's surface was 520x920 pixels, and after the change 600x1000;
#   - a4l then told the compositor the surface is 300x500 units, and its window as much;
#   - with grim installed, the output's last pixel has the app's color.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, bubblewrap and sway. Exits 77
# (skip) where any is missing.
#
# ACL_TEST_GL_RESIZE_KEEP=<dir> keeps the APK, the run's log and the screenshot there.
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run_view_resize_test import first, near, screenshot, skip, start_sway  # noqa: E402

W, H, SCALE, GAP = 600, 1000, 2, 20
COLOR = (230, 128, 26)


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_gl_window_resize_test.py <a4l> <android.jar>\n")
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

    keep = os.environ.get("ACL_TEST_GL_RESIZE_KEEP", "")
    work = tempfile.mkdtemp(prefix="a4l-gl-resize-")
    sway = None
    try:
        app = os.path.join(work, "app")
        cls = os.path.join(work, "cls")
        dexdir = os.path.join(work, "dex")
        for d in (app, cls, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "gl_fill/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), app])
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.glfill",
                                launcher="com.acl.glfill.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "glfill.apk")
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
        subprocess.run(msg + ["output", "HEADLESS-1", "resolution", f"{W}x{H}", "scale",
                              str(SCALE)], capture_output=True)
        subprocess.run(msg + ["gaps", "outer", "all", "set", str(GAP)], capture_output=True)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", WAYLAND_DEBUG="client",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        env.pop("ACL_FULLSCREEN", None)
        shot = os.path.join(work, "full.ppm")
        seen = {}

        def drive():
            # Once the window is there, and has shown frames for a while.
            end = time.monotonic() + 30
            while time.monotonic() < end:
                r = subprocess.run(msg + ["-t", "get_tree"], capture_output=True, text=True)
                if '"app_id": "com.acl.glfill"' in r.stdout:
                    break
                time.sleep(0.2)
            time.sleep(3.0)
            r = subprocess.run(msg + ['[app_id="com.acl.glfill"]', "fullscreen", "enable"],
                               capture_output=True, text=True)
            seen["sway"] = (r.stdout + r.stderr).strip()
            time.sleep(2.5)
            seen["shot"] = screenshot(display, shot)

        driver = threading.Thread(target=drive, daemon=True)
        driver.start()
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                            "--present"], env=env, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True, errors="replace", timeout=120)
        driver.join(timeout=10)
        out = p.stdout
        if keep:
            with open(os.path.join(keep, "run.log"), "w") as fh:
                fh.write(out)
            if seen.get("shot") and os.path.isfile(shot):
                shutil.copy(shot, keep)

        def fail(why):
            lines = [ln for ln in out.splitlines()
                     if "GLF:" in ln or "set_destination" in ln or "set_window_geometry" in ln
                     or "xdg_toplevel" in ln or "GL session" in ln]
            sys.stderr.write(f"FAIL: {why}\nsway said: {seen.get('sway')}\n"
                             + "\n".join(lines[-40:]) + "\n")
            return 1

        if "needs the GPU present path" in out or "CreateWayland failed" in out:
            return skip("no GPU present path here", out[-2000:])
        if "GLF: done" not in out:
            sys.stderr.write(f"FAIL: the fixture did not finish\n{out[-4000:]}\n")
            return 1
        tile = f"GLF: size {W - 2 * GAP * SCALE}x{H - 2 * GAP * SCALE}"
        full = f"GLF: size {W}x{H}"
        if tile not in out:
            return fail(f"the app's surface was never the tile's size ({tile})")
        at = out.find(full, out.find(tile))
        if at < 0:
            return fail(f"the app was not given the screen ({full})")
        # Said when the new size was taken, which is before the app heard of it.
        taken = out.rfind("GL session: resized", 0, at)
        if taken < 0:
            return fail("no resize was taken before the app's surface changed")
        before = out.rfind("\n", 0, out.rfind("xdg_toplevel", 0, taken))
        told = out[before:]
        uw, uh = W // SCALE, H // SCALE
        if f"set_destination({uw}, {uh})" not in told:
            return fail(f"the compositor was not told the surface is {uw}x{uh} units")
        if f"set_window_geometry(0, 0, {uw}, {uh})" not in told:
            return fail(f"the compositor was not told the window is {uw}x{uh} units")
        pixels = "no screenshot (grim not installed)"
        if seen.get("shot"):
            px = seen["shot"]
            for x, y in ((W - 3, H - 3), (W // 2, H // 2), (2, 2)):
                if not near(px(x, y), COLOR):
                    return fail(f"the pixel at {x},{y} is {px(x, y)}, not the app's {COLOR}")
            pixels = "the app's color reaches the output's last pixel"
        sys.stdout.write("OK: a GL window made fullscreen after its first frames tells the "
                         f"compositor its new size; {pixels}\n")
        return 0
    finally:
        if sway is not None:
            sway.kill()
            sway.wait()
        if not keep:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
