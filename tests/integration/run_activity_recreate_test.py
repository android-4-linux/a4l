# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/activity_recreate; the Weston helpers
# of run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# Activity.recreate() makes the Activity again. It did nothing, and Messenger, whose splash
# screen calls it to be replaced by the real one, stayed on its splash screen.
#
# The fixture's AppComponentFactory makes a splash screen for the main Activity, and the real
# one once that has called recreate(). The real one then calls it with a saved state, a typed
# text and an object to keep, and again while an Activity it waits for a result from is over
# it: it is made again stopped, and gets the result. The lifecycle calls have Android's order,
# and the last one made is what the screen shows.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain with aapt2 and framework-res.apk,
# Weston with its kiosk shell and weston-screenshooter, and a render node. Exits 77 (skip) where
# any of these is missing.
#
# Usage: run_activity_recreate_test.py <a4l> <android.jar>
import glob
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

from run_gl_surfaceview_test import H, W, first, shot, start_weston
from run_video_plane_test import skip

MAIN = "com.acl.recreate.Main"
WANT = [f"factory {MAIN} ready=false",
        "splash is .Main, The main one",
        "splash goes on after recreate()",
        "splash destroyed changing=true",
        f"factory {MAIN} ready=true",
        "1 created saved=0 kept=false state=true action=android.intent.action.MAIN",
        "1 started", "1 restored field=''", "1 resumed",
        "1 paused", "1 stopped", "1 saved", "1 destroyed changing=true",
        f"factory {MAIN} ready=true",
        "2 created saved=1 kept=true state=true action=android.intent.action.MAIN",
        "2 started", "2 restored field='typed'", "2 resumed",
        "2 paused", "2 stopped",
        "2 saved", "2 destroyed changing=true",
        f"factory {MAIN} ready=true",
        "3 created saved=2 kept=true state=true action=android.intent.action.MAIN",
        "3 started", "3 restored field='typed'", "3 stopped",
        "3 started", "3 result 5 -1 done", "3 resumed"]
GREEN = (0, 255, 0)


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_activity_recreate_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    runtime_dir = os.environ.get("XDG_RUNTIME_DIR", "")
    if not runtime_dir or not os.path.isdir(runtime_dir):
        return skip("XDG_RUNTIME_DIR not set")
    if not os.path.isfile(android_jar):
        return skip("no staged android.jar")
    root = os.path.abspath(os.environ.get("ACL_AOSP_ROOT", os.path.join(home, "..", "..", "..")))
    d8 = os.path.join(home, "bin", "d8")
    aapt2 = os.path.join(home, "bin", "aapt2")
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("d8", d8), ("aapt2", aapt2), ("zipalign", zipalign),
                       ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")
    fres = sorted(glob.glob(os.path.join(
        root, "out/target/product/*/system/framework/framework-res.apk")))
    if not fres:
        return skip("framework-res.apk not built")

    def run(cmd):
        subprocess.run(cmd, check=True, capture_output=True, text=True)

    fixture = os.path.join(src_root, "tests/fixtures/activity_recreate")
    work = tempfile.mkdtemp(prefix="a4l-recreate-")
    weston = app = None
    lines = []
    try:
        cls, dexdir = os.path.join(work, "cls"), os.path.join(work, "dex")
        os.makedirs(cls)
        os.makedirs(dexdir)
        linked, apk = os.path.join(work, "linked.apk"), os.path.join(work, "recreate.apk")
        run([aapt2, "link", "-o", linked, "--manifest",
             os.path.join(fixture, "AndroidManifest.xml"), "-I", fres[0]])
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixture, "Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["zip", "-X", "-0", "-j", "-q", linked, os.path.join(dexdir, "classes.dex")])
        run([zipalign, "-f", "4", linked, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_AUDIO="null",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                                "--present"], env=env, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True, errors="replace",
                               start_new_session=True)
        done = threading.Event()

        def read():
            for line in app.stdout:
                lines.append(line)
                if WANT[-1] in line:
                    done.set()
            done.set()
        reader = threading.Thread(target=read, daemon=True)
        reader.start()
        done.wait(60)
        if app.poll() == 77:
            return skip("run-apk.sh (vendored framework not built)")
        # The last one made is on the screen, within a few frames.
        got = None
        for _ in range(20):
            image = shot(display, work)
            if image is not None:
                w, _h, px = image
                at = (H * 3 // 4 * w + W // 2) * 3
                got = tuple(px[at:at + 3])
                if got == GREEN:
                    break
            time.sleep(0.25)
        said = [ln.split("RECREATE: ", 1)[1].strip() for ln in list(lines)
                if "RECREATE: " in ln and "$Child" not in ln]
        if said != WANT or got != GREEN:
            at = next((i for i, (a, b) in enumerate(zip(said, WANT)) if a != b),
                      min(len(said), len(WANT)))
            sys.stderr.write(f"FAIL: the screen is {got}, not {GREEN}; call {at} is "
                             f"{said[at:at + 3]}, not {WANT[at:at + 3]}\n")
            sys.stderr.write("".join(ln for ln in lines if "RECREATE: " in ln or "recreate" in ln
                                     or "\tat " in ln or "activity-stack" in ln)[-5000:])
            return 1
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        for p in (app, weston):
            if p is not None and p.poll() is None:
                os.killpg(p.pid, signal.SIGKILL)
                p.wait()
        shutil.rmtree(work, ignore_errors=True)

    sys.stdout.write("OK: a splash screen was replaced by the real Activity, which kept its state "
                     "and its object, and got a result after it was made again under another\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
