# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/back_key/Main.java; the Weston
# helpers of run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# Back reaches the app as a key before a4l acts on it. An Activity that takes the key in
# onKeyDown and onKeyUp keeps it and is not finished; one that leaves it gets onBackPressed
# and finishes. a4l finished the top Activity itself and gave the app no key: a swipe from the
# edge on a PinePhone Pro destroyed a game's Activity where the game would have taken the
# key, and the game shown again hung in its second Activity's onStart.
#
# The fixture takes the first Back and leaves the second. The test sends Escape twice, which
# a4l gives as Back.
#
# A second run has android:enableOnBackInvokedCallback in the manifest. There Android gives no
# key: Back runs the callback the app registered, and with none left the Activity's own, which
# finishes it. a4l dropped such a callback with the framework's "not enabled" warning: the
# Play Store's and a game's were, and Back went past both.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston with its kiosk shell, and a
# render node. Exits 77 (skip) where any of these is missing.
#
# Usage: run_back_key_test.py <a4l> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_gl_surfaceview_test import first, start_weston
from run_video_plane_test import skip


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_back_key_test.py <a4l> <android.jar>\n")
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
    work = tempfile.mkdtemp(prefix="a4l-back-key-")
    weston = app = None
    out = ""
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "back_key/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        package = "com.acl.backkey"
        apks = {}
        for callbacks in (False, True):
            with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
                fh.write(build_axml(utf8=True, package=package, launcher=f"{package}.Main",
                                    back_callbacks=True if callbacks else None))
            unaligned = os.path.join(work, f"u{callbacks}.apk")
            apks[callbacks] = os.path.join(work, f"backkey{callbacks}.apk")
            run(["zip", "-X", "-0", "-j", "-q", unaligned,
                 os.path.join(appdir, "AndroidManifest.xml"),
                 os.path.join(appdir, "classes.dex")])
            run([zipalign, "-f", "4", unaligned, apks[callbacks]])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        for callbacks in (False, True):
            env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                       ACL_PRESENT_GPU="1", ACL_IDLE_GATE="0",
                       # Escape (xkb keysym) twice, 2 s in.
                       ACL_TEST_MS="1", ACL_TEST_KEYS="65307,65307", ACL_TEST_KEYS_AT="2000",
                       XDG_CACHE_HOME=os.path.join(work, f"cache{callbacks}"),
                       XDG_DATA_HOME=os.path.join(work, f"data{callbacks}"))
            app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apks[callbacks],
                                    "--verify=off", "--present"], env=env,
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                   errors="replace", start_new_session=True)
            deadline = time.monotonic() + 90
            lines = []
            for line in app.stdout:
                lines.append(line)
                if "BACKKEY: done" in line or time.monotonic() > deadline:
                    break
            out = "".join(lines)
            if app.poll() == 77:
                return skip("run-apk.sh (vendored framework not built)", out[-2000:])
            if app.poll() is None:
                os.killpg(app.pid, 15)
                app.wait(timeout=10)

            def fail(why):
                own = "".join(line for line in lines if "BACKKEY:" in line)
                sys.stderr.write(f"FAIL (back callbacks {callbacks}): {why}\n"
                                 f"The fixture's log:\n{own}\n{out[-6000:]}\n")
                return 1

            if callbacks:
                if "BACKKEY: callback invoked finishing=false" not in out:
                    return fail("the app's back callback was not run")
                if "BACKKEY: down taken" in out:
                    return fail("an app with back callbacks was given Back as a key")
                if out.count("BACKKEY: callback invoked") != 1:
                    return fail("the callback ran again after the app took it back")
                if "BACKKEY: destroyed taken=0" not in out:
                    return fail("Back with no callback of the app's left did not finish it")
                continue
            if "BACKKEY: callback invoked" in out:
                return fail("a callback ran for an app that did not ask for back callbacks")
            if "BACKKEY: down taken" not in out:
                return fail("the Activity was not given Back as a key")
            if "BACKKEY: up taken finishing=false pressed=false" not in out:
                return fail("the Back the Activity took finished it, or reached onBackPressed")
            if "BACKKEY: onBackPressed taken=1" not in out:
                return fail("the Back the Activity left alone did not reach onBackPressed")
            if "BACKKEY: destroyed taken=1 pressed=true" not in out:
                return fail("the Back the Activity left alone did not finish it")
            if out.count("BACKKEY: onBackPressed") != 1:
                return fail("onBackPressed ran more than once")
        sys.stdout.write("OK: Back is the key of an app without back callbacks, and the"
                         " callback of one with them\n")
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
