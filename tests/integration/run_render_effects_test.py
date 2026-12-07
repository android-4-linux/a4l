# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/render_effects/Main.java; the Weston
# helpers of run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# RenderEffect's runtime shader, shader, bitmap and blend factories. a4l's graphics library
# returned no effect from them, and RenderEffect's constructor throws on that ("nativePtr is
# null"): f.cking.software's Compose screen drew nothing. The fixture puts one of each on a
# red view; each must be made, and each view must show the color its effect gives it.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston with its kiosk shell and
# weston-screenshooter, and a render node. Exits 77 (skip) where any of these is missing.
#
# Usage: run_render_effects_test.py <a4l> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_gl_surfaceview_test import first, shot, start_weston
from run_video_plane_test import skip

NAMES = ("runtime shader", "shader", "bitmap", "blend")
# What each effect makes of the view's red, and the least share of its 160 x 160 that must
# show it.
COLORS = {"runtime shader": (0, 255, 0), "shader": (0, 0, 255), "bitmap": (255, 255, 0),
          "blend": (255, 0, 255)}
AT_LEAST = 160 * 160 * 3 // 4
TOLERANCE = 24


def count(px, color):
    n = 0
    for i in range(0, len(px), 3):
        if all(abs(px[i + k] - color[k]) <= TOLERANCE for k in range(3)):
            n += 1
    return n


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_render_effects_test.py <a4l> <android.jar>\n")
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
    work = tempfile.mkdtemp(prefix="a4l-render-effects-")
    weston = app = None
    out = ""
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "render_effects/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        package = "com.acl.rendereffects"
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=package, launcher=f"{package}.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "rendereffects.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="40", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                "--verify=off", "--present"], env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                               errors="replace", start_new_session=True)
        deadline = time.monotonic() + 60
        lines = []
        drawn = 0
        for line in app.stdout:
            lines.append(line)
            if "nTraverse: drawn" in line:
                drawn += 1
            # A few frames after the first, for the effects to be composited.
            if drawn >= 5 or time.monotonic() > deadline:
                break
        out = "".join(lines)
        if app.poll() == 77:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        own = "".join(line for line in lines if "RENDEREFFECTS:" in line)
        failed = [f"{n}: not made" for n in NAMES if f"RENDEREFFECTS: made {n}" not in out]
        failed += [line.split("RENDEREFFECTS: ", 1)[1].strip() for line in lines
                   if "RENDEREFFECTS: FAILED" in line]
        if not failed:
            time.sleep(1)
            image = shot(display, work)
            if image is None:
                failed.append("no screenshot")
            else:
                _, _, px = image
                for n in NAMES:
                    got = count(px, COLORS[n])
                    if got < AT_LEAST:
                        failed.append(f"{n}: {got} pixels of {COLORS[n]}, not {AT_LEAST}")
        if failed:
            sys.stderr.write("FAIL:\n  " + "\n  ".join(failed)
                             + f"\nThe fixture's log:\n{own}\n{out[-6000:]}\n")
            return 1
        sys.stdout.write("OK: runtime shader, shader, bitmap and blend effects made, each "
                         "view showing its effect's color\n")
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
