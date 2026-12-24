# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/move_to_back/Main.java. No GPL-3.0
# sources.
#
# An app that moves itself to the back (Activity.moveTaskToBack), as a game does on Back at
# its first screen, and is asked for again from its launcher entry (`a4l open`).
#
# A fixture app, registered with a broker, calls moveTaskToBack 1.5 s after it is resumed.
# The test asserts, for a GLSurfaceView app (the GL present) and for an app of views (the
# View-tree present):
#   - the call is answered true, the Activity is paused and stopped, and a GL app is told
#     its surface is gone; a4l takes the window off the screen and the process runs on;
#   - nothing is drawn while it is in the back;
#   - `a4l open` brings it back: onRestart, onStart, onResume in that order, a GL app has
#     a surface again, and it draws again;
#   - with no broker the call is answered false and the app stays as it is.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, bubblewrap and a headless
# Weston, which it starts on a socket of its own. Exits 77 (skip) where any is missing.
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run_gl_surface_test import SKIP, first, skip, start_weston  # noqa: E402

PACKAGE = "com.acl.movetoback"
MIN_FRAMES = 20  # in 1.5 s; a renderer that draws at all draws far more


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_move_to_back_test.py <a4l> <android.jar>\n")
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

    work = tempfile.mkdtemp(prefix="a4l-movetoback-")
    weston = None
    procs = []
    try:
        app, cls, dexdir = (os.path.join(work, d) for d in ("app", "cls", "dex"))
        for d in (app, cls, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "move_to_back/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), app])
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "move-to-back.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(app, "AndroidManifest.xml"), os.path.join(app, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
        if weston is None:
            return skip(display)
        base = {k: v for k, v in os.environ.items()
                if k not in ("ACL_BROKER", "ACL_BROKER_FD", "ACL_PROCESS", "ACL_APP_UID")}
        base.update(WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                    ACL_PRESENT_GPU="1", DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent")
        runner = [os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off", "--present"]

        def fail(why, out):
            sys.stderr.write(f"FAIL: {why}\n{out[-6000:]}\n")
            return 1

        def part(tag, **more):
            """One app run with a broker of its own. Returns (error, summary, output)."""
            here = os.path.join(work, tag)
            os.makedirs(os.path.join(here, "run"), 0o700)
            sock = os.path.join(here, "run", "broker.sock")
            env = dict(base, XDG_CACHE_HOME=os.path.join(here, "cache"),
                       XDG_DATA_HOME=os.path.join(here, "data"), **more)
            blog = open(os.path.join(here, "broker.log"), "w")
            broker = subprocess.Popen(
                [acl, "broker", "--socket=" + sock, "--uids=" + os.path.join(here, "uids")],
                env=env, stdout=blog, stderr=subprocess.STDOUT, start_new_session=True)
            procs.append(broker)
            for _ in range(100):
                if os.path.exists(sock):
                    break
                time.sleep(0.05)
            if not os.path.exists(sock):
                return "the broker did not start", None, ""
            log_path = os.path.join(here, "app.log")
            with open(log_path, "w") as log:
                proc = subprocess.Popen(runner, env=dict(env, ACL_BROKER=sock), stdout=log,
                                        stderr=subprocess.STDOUT, start_new_session=True)
            procs.append(proc)

            def said():
                with open(log_path, errors="replace") as fh:
                    return fh.read()

            def wait_for(text, seconds):
                deadline = time.monotonic() + seconds
                while time.monotonic() < deadline:
                    if text in said() or proc.poll() is not None:
                        break
                    time.sleep(0.2)
                return text in said()

            if not wait_for("MTB: onStop", 120):
                out = said()
                if "needs the GPU present path" in out or "CreateWayland failed" in out:
                    return "SKIP", "no GPU present path here", out
                if proc.poll() == SKIP:
                    return "SKIP", "run-apk.sh (vendored framework not built)", out
                return "the app was not stopped after moveTaskToBack", None, out
            if not wait_for("moveTaskToBack: the window is off the screen", 10):
                return "a4l did not take the window off the screen", None, said()
            out = said()
            if "MTB: moveTaskToBack true" not in out:
                return "moveTaskToBack was not answered true", None, out
            if out.index("MTB: onPause") > out.index("MTB: onStop"):
                return "onStop came before onPause", None, out
            gl = "views" not in more.values()
            if gl and "MTB: surfaceDestroyed 1" not in out:
                return "the GL app was not told its surface is gone", None, out
            # In the back: it runs on and draws nothing.
            time.sleep(1.5)
            if proc.poll() is not None:
                return f"the app ended in the back (exit {proc.returncode})", None, said()
            p = subprocess.run([acl, "open", PACKAGE, "--socket=" + sock], env=env,
                               capture_output=True, text=True, timeout=30)
            if p.returncode != 0:
                return f"`a4l open` exit {p.returncode}: {p.stdout + p.stderr}", None, said()
            if not wait_for("MTB: done", 60):
                return "the app did not come back", None, said()
            out = said()
            if "services: asked to show: it was in the back" not in out:
                return "the app was not shown as one in the back", None, out
            order = [out.find(t) for t in ("MTB: onStop", "MTB: onRestart", "MTB: onStart\n",
                                           "MTB: onResume 2")]
            again = out.find("MTB: onStart\n", order[1])
            if -1 in order or again < order[1] or again > order[3]:
                return "not restarted, started and resumed in that order", None, out
            stopped = int(re.search(r"MTB: onStop frames (\d+)", out).group(1))
            restarted = int(re.search(r"MTB: onRestart frames (\d+)", out).group(1))
            # One a renderer had begun when it was stopped is allowed.
            if restarted - stopped > 1:
                return f"{restarted - stopped} frames were drawn in the back", None, out
            m = re.search(r"MTB: done frames (\d+) since (\d+) created (\d+) destroyed (\d+)",
                          out)
            if int(m.group(2)) < MIN_FRAMES:
                return f"{m.group(2)} frame(s) drawn after it came back", None, out
            if gl and (m.group(3), m.group(4)) != ("2", "1"):
                return (f"the GL surface was created {m.group(3)} time(s) and destroyed"
                        f" {m.group(4)}"), None, out
            if "UnsatisfiedLinkError" in out or "FATAL EXCEPTION" in out:
                return "an exception on the way", None, out
            try:
                proc.wait(timeout=20)
            except subprocess.TimeoutExpired:
                return "the app did not end", None, said()
            return None, f"{tag}: {stopped} frames, {m.group(2)} more after it came back", out

        said = []
        for tag, more in (("gl", {}), ("views", {"ACL_TEST_MTB": "views"})):
            err, summary, out = part(tag, **more)
            if err == "SKIP":
                return skip(summary, out[-2000:])
            if err:
                return fail(f"{tag}: {err}", out)
            said.append(summary)

        # With no broker nothing could bring it back: answered false, and it stays.
        here = os.path.join(work, "alone")
        p = subprocess.run(runner, env=dict(base, ACL_RUN_TIMEOUT="6",
                                            XDG_CACHE_HOME=os.path.join(here, "cache"),
                                            XDG_DATA_HOME=os.path.join(here, "data")),
                           capture_output=True, text=True, timeout=120)
        out = p.stdout + p.stderr
        if "MTB: moveTaskToBack false" not in out or "MTB: onPause" in out:
            return fail("with no broker: the app was not left as it is", out)
        sys.stdout.write("OK: " + "; ".join(said) + "; with no broker it stays\n")
        return 0
    finally:
        for proc in procs:
            if proc.poll() is None:
                try:
                    os.killpg(proc.pid, 15)
                except (ProcessLookupError, PermissionError):
                    pass
        for proc in procs:
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
        if weston is not None:
            weston.terminate()
            try:
                weston.wait(timeout=5)
            except subprocess.TimeoutExpired:
                weston.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
