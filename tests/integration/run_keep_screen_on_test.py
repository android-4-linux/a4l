#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/keepscreen/Main.java. No GPL-3.0
# sources.
#
# An app that asks for the screen to stay on, and what the compositor is told.
#
# The fixture asks with its window's flag, with a view, with a dialog's window and with a
# view in a dialog, and stops asking each time. A headless sway says of each window whether
# it holds the idle timeout off (`inhibit_idle` in its tree). The test asserts that at the
# end of each step sway says what the fixture expects.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, bubblewrap and sway. Exits 77
# (skip) where any is missing.
#
# ACL_TEST_KEEPSCREEN_KEEP=<dir> keeps the APK and the run's log there.
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run_view_resize_test import first, skip, start_sway  # noqa: E402

PACKAGE = "com.acl.keepscreen"
STEPS = 12


def inhibited(msg):
    """Whether a window in sway's tree holds the idle timeout off; None with no window."""
    p = subprocess.run(msg + ["-t", "get_tree"], capture_output=True, text=True, timeout=20)
    try:
        nodes = [json.loads(p.stdout)]
    except ValueError:
        return None
    seen = None
    while nodes:
        n = nodes.pop()
        nodes += n.get("nodes", []) + n.get("floating_nodes", [])
        if n.get("pid") and "inhibit_idle" in n:
            seen = bool(seen) or n["inhibit_idle"]
    return seen


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_keep_screen_on_test.py <a4l> <android.jar>\n")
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

    keep = os.environ.get("ACL_TEST_KEEPSCREEN_KEEP", "")
    work = tempfile.mkdtemp(prefix="a4l-keepscreen-")
    sway = None
    try:
        app = os.path.join(work, "app")
        cls = os.path.join(work, "cls")
        dexdir = os.path.join(work, "dex")
        for d in (app, cls, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "keepscreen/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), app])
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=PACKAGE,
                                launcher="com.acl.keepscreen.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "keepscreen.apk")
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
        env = dict(os.environ)
        env.update(WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        runner = [os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off", "--present"]

        # Each step's name, what sway should say, and what it said last before the next one.
        steps, lines = [], []
        over = threading.Event()

        def watch():
            while not over.is_set():
                step = steps[-1] if steps else None
                said = inhibited(msg)
                # Taken wholly within the step: the next had not begun when sway answered.
                if step is not None and said is not None and steps[-1] is step:
                    step["said"] = said
                time.sleep(0.05)

        p = subprocess.Popen(runner, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True, errors="replace")
        late = threading.Timer(120, p.kill)
        late.start()
        watcher = threading.Thread(target=watch)
        watcher.start()
        done = False
        try:
            for line in p.stdout:
                lines.append(line)
                m = re.search(r"KS: (\S+) (on|off)\s*$", line)
                if m:
                    steps.append({"name": m[1], "want": m[2] == "on", "said": None})
                elif "KS: done" in line:
                    done = True
                    over.set()
            p.wait()
        finally:
            late.cancel()
            over.set()
            watcher.join()
        out = "".join(lines)
        if keep:
            with open(os.path.join(keep, "run.log"), "w") as fh:
                fh.write(out)
        if "needs the GPU present path" in out or "CreateWayland failed" in out:
            return skip("no GPU present path here", out[-2000:])

        def word(v):
            return "no window" if v is None else "held on" if v else "let go off"

        wrong = [f"{s['name']}: the screen is {word(s['said'])}, not {word(s['want'])}"
                 for s in steps if s["said"] is not s["want"]]
        if wrong or not done or len(steps) != STEPS:
            sys.stderr.write(out[-5000:])
            sys.stderr.write(f"\nFAIL: {len(steps)} steps of {STEPS}, done={done}\n")
            sys.stderr.write("".join(w + "\n" for w in wrong))
            return 1
        sys.stdout.write("OK: the screen is held on while a window or a view of the app asks, "
                         "and let go when it stops\n")
        return 0
    finally:
        if sway is not None:
            sway.kill()
            sway.wait()
        if not keep:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
