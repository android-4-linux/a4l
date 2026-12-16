# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/layout_transition/Main.java; the Weston
# helpers of run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# A ViewGroup with a LayoutTransition (android:animateLayoutChanges) finishes a change, in an
# Activity's window and in a Dialog's. Its animations are left with the ViewRootImpl, to start
# when the frame is drawn, and a4l, which draws its windows itself, never started them: the
# group took no layout from then on, and the list of accounts in Google Maps' menu did not open.
#
# The fixture shows a hidden list in a column of each window and waits for the column to be laid
# out with it.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston with its kiosk shell, and a
# render node. Exits 77 (skip) where any of these is missing.
#
# Usage: run_layout_transition_test.py <a4l> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile

from run_gl_surfaceview_test import first, start_weston
from run_video_plane_test import skip


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_layout_transition_test.py <a4l> <android.jar>\n")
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
    work = tempfile.mkdtemp(prefix="a4l-layout-transition-")
    weston = app = None
    out = ""
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "layout_transition/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        package = "com.acl.transition"
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=package, launcher=f"{package}.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "transition.apk")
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
        out, _ = app.communicate(timeout=120)
        if app.returncode == 77:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        own = "".join(line for line in out.splitlines(True) if "TRANSITION:" in line)
        for window in ("activity", "dialog"):
            if f"TRANSITION: {window} ok" not in own:
                sys.stderr.write(f"FAIL: the column in the {window}'s window did not open\n"
                                 f"The fixture's log:\n{own}\n{out[-6000:]}\n")
                return 1
        sys.stdout.write("OK: a column with a LayoutTransition opens in an Activity and in a "
                         "Dialog\n")
        return 0
    except subprocess.TimeoutExpired:
        sys.stderr.write("FAIL: the run did not end\n")
        return 1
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
