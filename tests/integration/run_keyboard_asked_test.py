# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/keyboard_asked/Main.java. No GPL-3.0
# sources.
#
# The keyboard stays up for a view that is no text editor, when the app asked for it. Flutter
# draws its fields in one such view: a4l looked for an editor after each touch and each start
# of input, found none, and sent away the keyboard the app had just shown.
#
# keyboard_compositor (tests/integration) says when the keyboard comes and goes. It must come
# twice, and go only when the app has no field any more and when the app hides it.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain and a render node. Exits 77 (skip)
# where any of these is missing.
#
# Usage: run_keyboard_asked_test.py <a4l> <android.jar> <keyboard_compositor>
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

from run_gl_surfaceview_test import first
from run_video_plane_test import skip


def main() -> int:
    if len(sys.argv) != 4:
        sys.stderr.write("usage: run_keyboard_asked_test.py <a4l> <android.jar> <compositor>\n")
        return 2
    acl, android_jar, compositor = sys.argv[1:4]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    if not os.path.isfile(android_jar):
        return skip("no staged android.jar")
    if not glob.glob("/dev/dri/renderD*"):
        return skip("no render node")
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
    work = tempfile.mkdtemp(prefix="a4l-kbask-")
    comp = app = None
    out = ""
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "keyboard_asked/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        package = "com.acl.keyboardasked"
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=package, launcher=f"{package}.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "keyboardasked.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        # A runtime directory of its own: the compositor's socket is the only one in it.
        run_dir = os.path.join(work, "run")
        os.makedirs(run_dir, mode=0o700)
        comp_log = os.path.join(work, "compositor.log")
        with open(comp_log, "wb") as log:
            comp = subprocess.Popen([compositor, "a4l-keyboard"], stdout=log, stderr=log,
                                    env=dict(os.environ, XDG_RUNTIME_DIR=run_dir),
                                    start_new_session=True)
        for _ in range(50):
            if os.path.exists(os.path.join(run_dir, "a4l-keyboard")):
                break
            time.sleep(0.1)
        else:
            sys.stderr.write("FAIL: the compositor did not start\n")
            return 1
        env = dict(os.environ, WAYLAND_DISPLAY="a4l-keyboard", XDG_RUNTIME_DIR=run_dir,
                   ACL_RUN_TIMEOUT="60",
                   ACL_BIN=acl,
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
            if "KBASK: done" in line or time.monotonic() > deadline:
                break
        out = "".join(lines)
        if app.poll() == 77:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])

        with open(comp_log, encoding="utf-8", errors="replace") as fh:
            seen = fh.read()

        def fail(why):
            own = "".join(line for line in lines if "KBASK:" in line or "keyboard:" in line)
            sys.stderr.write(f"FAIL: {why}\nThe fixture's log:\n{own}\nThe compositor's:\n"
                             f"{seen}\n{out[-4000:]}\n")
            return 1

        if "KBASK: done" not in out:
            return fail("the fixture did not finish")
        moves = re.findall(r"keyboard (up|away)", seen)
        if moves != ["up", "away", "up", "away"]:
            return fail(f"the keyboard was to come and go twice: {moves}")
        # When it goes, by the app's own steps.
        steps = re.findall(r"KBASK: ([a-z ]+)|IME (show|hide) \(", out)
        steps = [own.strip() or ime for own, ime in steps]
        if steps != ["shown", "show", "no field", "hide", "shown again", "show", "hidden",
                     "hide", "done"]:
            return fail(f"the keyboard came or went at the wrong step: {steps}")
        sys.stdout.write("OK: the keyboard the app asked for stayed until its field was gone\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        for proc in (app, comp):
            if proc is not None and proc.poll() is None:
                try:
                    os.killpg(proc.pid, 15)
                    proc.wait(timeout=10)
                except (OSError, subprocess.TimeoutExpired):
                    proc.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
