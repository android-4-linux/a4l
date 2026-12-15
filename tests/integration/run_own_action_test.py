# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/own_action/Main.java; the Weston helpers
# of run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# An app starts a screen of its own by an action it made up: an Intent with no component and no
# data. a4l matched only addresses (ACTION_VIEW with a scheme) against the app's own filters, so
# such a start went nowhere, and Play services' sign-in stopped at "no activity on a4l takes".
#
# The screen also holds an object with a method of a later Android. a4l's reflection over its
# methods threw NoClassDefFoundError for the return type a4l does not have, and the launch
# failed.
#
# The fixture must see its own screens resolve as on Android, and the started one must open.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston with its kiosk shell, and a
# render node. Exits 77 (skip) where any of these is missing.
#
# Usage: run_own_action_test.py <a4l> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_gl_surfaceview_test import first, start_weston
from run_video_plane_test import skip

PACKAGE = "com.acl.ownaction"
EXPECTED = (
    "next resolves to com.acl.ownaction.Main$Next",
    "unknown resolves to nothing",
    "bare resolves to com.acl.ownaction.Main$Bare",
    "bare for a start resolves to nothing",
    "send resolves to nothing",
    "send to itself resolves to com.acl.ownaction.Main$Send",
    "next of another app resolves to nothing",
    "next is open",
)


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_own_action_test.py <a4l> <android.jar>\n")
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
    work = tempfile.mkdtemp(prefix="a4l-own-action-")
    weston = app = None
    lines = []
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "own_action/android/app/ComponentCaller.java"),
             os.path.join(fixtures, "own_action/Main.java")])
        shutil.rmtree(os.path.join(cls, "android"))
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(
                utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main",
                activities=[
                    (f"{PACKAGE}.Main$Next", None, {"action": (f"{PACKAGE}.NEXT", ["DEFAULT"])}),
                    (f"{PACKAGE}.Main$Bare", None, {"action": (f"{PACKAGE}.BARE", [])}),
                    (f"{PACKAGE}.Main$Send", None,
                     {"action": ("android.intent.action.SEND", ["DEFAULT"])})]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "ownaction.apk")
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
        deadline = time.monotonic() + 90
        for line in app.stdout:
            lines.append(line)
            # a4l's word on the launch, which comes after the screen's own onResume.
            if f"{PACKAGE}.Main$Next " in line and "launchInternalActivity" in line:
                break
            if time.monotonic() > deadline:
                break
        out = "".join(lines)
        if app.poll() == 77:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])

        def fail(why):
            own = "".join(line for line in lines if "OWNACTION:" in line)
            sys.stderr.write(f"FAIL: {why}\nThe fixture's log:\n{own}\n{out[-6000:]}\n")
            return 1

        own = [line.split("OWNACTION: ", 1)[1].strip() for line in lines if "OWNACTION: " in line]
        failed = [line.strip() for line in lines
                  if "launchInternalActivity" in line and "failed" in line]
        if failed:
            return fail(f"the screen's launch failed: {failed[0]}")
        missing = [s for s in EXPECTED if s not in own]
        if missing:
            return fail(f"not seen: {missing}")
        sys.stdout.write("OK: an app's own action opens its own screen, one that holds a "
                         "method of a later Android\n")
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
