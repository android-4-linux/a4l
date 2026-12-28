#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/fullscreen/Main.java. No GPL-3.0
# sources.
#
# An app that hides the system bars, and the window it gets.
#
# A headless sway is given one 600x1000 output with a 40-unit gap around its tile, so a
# tiled window is 520x920 and a fullscreen one 600x1000. The fixture app sets
# FLAG_FULLSCREEN, and clears it 2.5 s later. The test asserts:
#   - with ACL_FULLSCREEN=app a4l asks for a fullscreen window, the app is given
#     600x1000, and when the app shows its bars again the window goes back to its tile;
#     a canvas added then gets one surface, of the new size;
#   - with nothing set, the tiled window (which does not fill its screen) is left alone;
#   - with ACL_FULLSCREEN=off it is left alone too.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, bubblewrap and sway. Exits 77
# (skip) where any is missing.
#
# ACL_TEST_FULLSCREEN_KEEP=<dir> keeps the APK and the runs' logs there.
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run_view_resize_test import first, skip, start_sway  # noqa: E402

W, H, GAP = 600, 1000, 40


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_fullscreen_test.py <a4l> <android.jar>\n")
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

    keep = os.environ.get("ACL_TEST_FULLSCREEN_KEEP", "")
    work = tempfile.mkdtemp(prefix="a4l-fullscreen-")
    sway = None
    try:
        app = os.path.join(work, "app")
        cls = os.path.join(work, "cls")
        dexdir = os.path.join(work, "dex")
        for d in (app, cls, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "fullscreen/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), app])
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.fullscreen",
                                launcher="com.acl.fullscreen.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "fullscreen.apk")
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
        subprocess.run(msg + ["gaps", "outer", "all", "set", str(GAP)], capture_output=True)
        env = dict(os.environ)
        env.update(WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        env.pop("ACL_FULLSCREEN", None)
        runner = [os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off", "--present"]

        def play(tag, **more):
            p = subprocess.run(runner, env=dict(env, **more), stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True, errors="replace",
                               timeout=120)
            if keep:
                with open(os.path.join(keep, f"run-{tag}.log"), "w") as fh:
                    fh.write(p.stdout)
            return p.stdout

        def fail(why, out):
            sys.stderr.write(f"FAIL: {why}\n{out[-6000:]}\n")
            return 1

        tile = f"{W - 2 * GAP}x{H - 2 * GAP}"

        # 1. ACL_FULLSCREEN=app: the app's wish is the window's.
        out = play("app", ACL_FULLSCREEN="app")
        if "needs the GPU present path" in out or "CreateWayland failed" in out:
            return skip("no GPU present path here", out[-2000:])
        if "FS: size" not in out:
            return fail("the app's view never got a size", out)
        if "window asked to be fullscreen" not in out:
            return fail("a4l did not ask for a fullscreen window", out)
        if f"View session: resized to {W}x{H}" not in out:
            return fail(f"the app was not given the screen, {W}x{H}", out)
        if "window no longer fullscreen" not in out:
            return fail("the window stayed fullscreen after the app showed its bars", out)
        back = out.rfind(f"View session: resized to {tile}")
        if back < out.find("window no longer fullscreen"):
            return fail(f"the window did not go back to its {tile} tile", out)
        if "FS: done" not in out:
            return fail("the fixture did not finish", out)
        # The canvas added as the window goes back has a surface of the new size only, not
        # one of the old size first and a change right after.
        given = re.findall(r"FS: surface (\d+x\d+)", out)
        size = re.findall(r"FS: size (\d+x\d+)", out)[-1]
        if given != [size]:
            return fail(f"the canvas's surface was given the sizes {given}, not [{size}]", out)

        # 2. Nothing set: a window that does not fill its screen is left alone.
        out = play("default")
        if "FS: done" not in out:
            return fail("default: the fixture did not finish", out)
        if "window asked to be fullscreen" in out:
            return fail("default: a tiled window was made fullscreen", out)
        if f"View session: resized to {tile}" not in out:
            return fail(f"default: the app was not given its {tile} tile", out)

        # 3. ACL_FULLSCREEN=off.
        out = play("off", ACL_FULLSCREEN="off")
        if "FS: done" not in out:
            return fail("off: the fixture did not finish", out)
        if "window asked to be fullscreen" in out:
            return fail("off: the window was made fullscreen", out)

        sys.stdout.write("OK: fullscreen while the app hides its bars with ACL_FULLSCREEN=app; "
                         "a tiled window left alone by default and with off\n")
        return 0
    finally:
        if sway is not None:
            sway.kill()
            sway.wait()
        if not keep:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
