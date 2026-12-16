# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/link_hop/Main.java; the Weston helpers
# of run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# A screen that takes the app's own links passes one on to the main screen already in the
# task, by starting it with FLAG_ACTIVITY_CLEAR_TOP, from its own onStart or onResume. That
# clears it from the task while a4l is still starting it. a4l went on to start and resume the
# screen it had just destroyed: the launch failed ("FragmentManager has been destroyed" from
# Waze's launch screen), and a4l then dropped the link as one no app could open.
#
# The fixture's main screen opens a link in the app's scheme; the link screen passes it on
# from onStart. The main screen then opens a second link, passed on from onResume. The main
# screen must be given both, the launch must not fail or be dropped, and the link screen must
# be destroyed once each time, get no lifecycle call after that, and never be put on screen.
#
# The second link is passed to the main screen by an <activity-alias> of it, and the app is
# started by that name too (--main). An alias is not a class: a4l tried to load it as one, and
# YouTube, which follows its links to one, showed nothing.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston with its kiosk shell, and a
# render node. Exits 77 (skip) where any of these is missing.
#
# Usage: run_link_hop_test.py <a4l> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_gl_surfaceview_test import first, start_weston
from run_video_plane_test import skip

PACKAGE = "com.acl.linkhop"
ALIAS = f"{PACKAGE}.Home"
SCHEME = "a4l-test-hop"
STEPS = ("start", "resume")


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_link_hop_test.py <a4l> <android.jar>\n")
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
    work = tempfile.mkdtemp(prefix="a4l-link-hop-")
    weston = app = None
    lines = []
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "link_hop/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(
                utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main",
                activities=[(f"{PACKAGE}.Main$Link", None,
                             {"exported": True, "view": SCHEME}),
                            (ALIAS, None, {"exported": False, "alias": f"{PACKAGE}.Main"})]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "linkhop.apk")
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
                                "--verify=off", "--present", f"--main={ALIAS}"], env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                               errors="replace", start_new_session=True)
        deadline = time.monotonic() + 90
        last = f"LINKHOP: main given {SCHEME}://hop/{STEPS[-1]}"
        given_at = None
        for line in app.stdout:
            lines.append(line)
            if given_at is None and last in line:
                given_at = time.monotonic()
            # Two seconds more, for a call to a destroyed screen that should not come.
            if given_at is not None and time.monotonic() - given_at > 2:
                break
            if time.monotonic() > deadline:
                break
        out = "".join(lines)
        if app.poll() == 77:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])

        def fail(why):
            own = "".join(line for line in lines if "LINKHOP:" in line)
            sys.stderr.write(f"FAIL: {why}\nThe fixture's log:\n{own}\n{out[-6000:]}\n")
            return 1

        own = [line.split("LINKHOP: ", 1)[1].strip() for line in lines if "LINKHOP: " in line]
        failed = [line.strip() for line in lines
                  if "launchInternalActivity" in line and "failed" in line]
        if failed:
            return fail(f"the link screen's launch failed: {failed[0]}")
        dropped = [line.strip() for line in lines if "startActivity suppressed" in line]
        if dropped:
            return fail(f"a link was dropped: {dropped[0]}")
        for step in STEPS:
            given = own.count(f"main given {SCHEME}://hop/{step}")
            if given != 1:
                return fail(f"the main screen was given the {step} link {given} times, not once")
            mine = [s for s in own if s.startswith(f"link {step} ")]
            if mine.count(f"link {step} onDestroy") != 1:
                return fail(f"the {step} link screen was not destroyed once: {mine}")
            after = mine[mine.index(f"link {step} onDestroy") + 1:]
            if after:
                return fail(f"the {step} link screen was called after onDestroy: {after}")
        shown = [line.strip() for line in lines
                 if f"launchInternalActivity: {PACKAGE}.Main$Link " in line
                 and ("presented" in line or "launched" in line)]
        if shown:
            return fail(f"a cleared link screen was put on screen: {shown[0]}")
        sys.stdout.write("OK: a link screen cleared from onStart and from onResume passed each "
                         "link on, and got no call after it was destroyed\n")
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
