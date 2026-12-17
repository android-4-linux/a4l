# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/first_start/Main.java; the Weston
# helpers of run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# An app's first Activity is launched from native code, the ones after it from Java. The first
# one has to carry FLAG_ACTIVITY_NEW_TASK in its Intent, as a launcher gives it, and one that
# finishes in onCreate or onStart has to stop there: no onStart after the one, no onResume after
# the other. Chrome starts itself again without the flag, and throws from onStart once it has
# finished.
#
# The screen it starts checks three more things that ended Chrome: an androidx lifecycle whose
# enums have no values() (a code shrinker removes it) still reaches RESUMED, a window with
# FLAG_HARDWARE_ACCELERATED can be added, and ProxyInfo.getExclusionList returns an array.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston with its kiosk shell, and a
# render node. Exits 77 (skip) where any of these is missing.
#
# Usage: run_first_start_test.py <a4l> <android.jar>

import glob
import os
import shutil
import subprocess
import sys
import tempfile

from run_gl_surfaceview_test import first, start_weston
from run_video_plane_test import skip

PACKAGE = "com.acl.first"


def drop_values(path):
    """Renames an enum's values() in its class file, so that it has none. The name is an entry
    of its own in the constant pool: tag 1, length 6."""
    with open(path, "rb") as fh:
        data = fh.read()
    name = b"\x01\x00\x06values"
    if data.count(name) != 1:
        raise ValueError(f"{path}: no single values() to rename")
    with open(path, "wb") as fh:
        fh.write(data.replace(name, b"\x01\x00\x06gone__"))


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_first_start_test.py <a4l> <android.jar>\n")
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
    work = tempfile.mkdtemp(prefix="a4l-first-start-")
    weston = app = None
    lines = []
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "first_start/Main.java")])
        for name in ("Event", "State"):
            drop_values(os.path.join(cls, f"com/acl/first/Main${name}.class"))
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(
                utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main$Router",
                activities=[(f"{PACKAGE}.Main$Late", None),
                            (f"{PACKAGE}.Main$Next", None)]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "first.apk")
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
        def steps(extra):
            """Runs the app; returns its "FIRST:" lines, or None where run-apk.sh skips."""
            nonlocal app
            lines.clear()
            app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                    "--verify=off", "--present"] + extra, env=env,
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                   errors="replace", start_new_session=True)
            for line in app.stdout:  # ends with the app, by ACL_RUN_TIMEOUT at the latest
                lines.append(line)
            if app.wait() == 77:
                return None
            return [line.split("FIRST: ", 1)[1].strip() for line in lines if "FIRST: " in line]

        # What each must have done itself, in order. Next's steps come in between.
        runs = (("router", [], ["onCreate newTask=true", "onDestroy"]),
                ("late", [f"--main={PACKAGE}.Main$Late"],
                 ["onCreate newTask=true", "onStart", "onStop", "onDestroy"]))
        wants = ("next onResume", "registry RESUMED", "values absent", "window added",
                 "proxy [a.example, b.example] 0", "next done")
        wrong = []
        for who, extra, expected in runs:
            own = steps(extra)
            if own is None:
                return skip("run-apk.sh (vendored framework not built)", "".join(lines)[-2000:])
            got = [line[len(who) + 1:] for line in own if line.startswith(who + " ")]
            if got != expected:
                wrong.append(f"{who}: {got}, not {expected}")
            wrong += [f"{who}: no \"{want}\"" for want in wants if want not in own]
            if wrong:
                sys.stderr.write("FAIL: " + "\n      ".join(wrong) + "\nThe fixture's log:\n  "
                                 + "\n  ".join(own) + "\n" + "".join(lines)[-6000:] + "\n")
                return 1
        sys.stdout.write("OK: the first Activity started as Android starts it, and what it "
                         "started ran\n")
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
