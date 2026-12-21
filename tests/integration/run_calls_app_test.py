# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness, after run_modem_app_test.py;
# tests/fixtures/calls/Main.java; Android's public TelephonyManager documentation.
# No GPL-3.0 sources.
#
# An app follows the calls of the host's modem. The fixture has a TelephonyCallback, a
# PhoneStateListener and a receiver for PHONE_STATE in its manifest, and asks TelecomManager and
# TelephonyManager too; run_modem_test.py's pretend ModemManager has a call that rings, is
# answered and ends, one that is missed and one that is made. Each way is to tell of each change
# once. Who calls is told to an app that the user lets know (calls-read) and, in a second run,
# not to one without. a4l's own log holds no number.
#
# Needs a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node, a Wayland
# compositor, dbus-daemon and python-dbusmock. It starts a headless Weston on its own socket
# unless ACL_TEST_WAYLAND_DISPLAY names one. Exits 77 (skip) where any of these is missing.
#
# Usage: run_calls_app_test.py <a4l> <android.jar>
import base64
import glob
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

from run_modem_test import Mock
from run_notify_test import first, skip, start_bus, start_weston, stop

PACKAGE = "com.acl.calls"
STATE = "android.intent.action.PHONE_STATE"
CALLER = "+15555550100"
NAMES = {0: "IDLE", 1: "RINGING", 2: "OFFHOOK"}


def told(state, number="nobody"):
    """What each way of following calls tells of one change."""
    return sorted([f"callback {state}", f"listener {state} from {number}",
                   f"broadcast {NAMES[state]} from {number}",
                   f"asked {state}/{state} in call {str(state != 0).lower()} accounts 0"])


def main():
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_calls_app_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    try:
        import dbus
        import dbusmock  # noqa: F401
    except ImportError as e:
        return skip(f"{e.name} (python-dbusmock) not found")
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
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("d8", d8), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    work = tempfile.mkdtemp(prefix="a4l-calls-app-")
    weston = daemon = app = mock = None
    log_path = os.path.join(work, "app.log")
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        appdir = os.path.join(work, "app")
        cls = os.path.join(work, "cls")
        dexdir = os.path.join(work, "dex")
        for d in (appdir, cls, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "calls/Main.java")])
        run([d8, "--min-api", "26", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(
                utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main",
                permissions=["android.permission.READ_CALL_LOG"],
                receivers=[(f"{PACKAGE}.Main$Declared", [STATE], {"exported": True})]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "calls.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        daemon, address = start_bus(work)
        if daemon is None:
            return skip(address)
        # The private bus is the system bus, where ModemManager is, and nothing else: there is
        # no permission store, so ACL_ALLOW_DEVICES decides.
        env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=address,
                   DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent",
                   WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="120", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_AUDIO="null",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        env.pop("ACL_MODEM_BACKEND", None)
        env.pop("ACL_ALLOW_DEVICES", None)
        mock = Mock(dbus, dbus.bus.BusConnection(address), env)
        mock.plug_in(state=8, lock=1, registration=1)

        def log():
            with open(log_path, errors="replace") as fh:
                return fh.read()

        def wait(text, limit):
            end = time.monotonic() + limit
            while time.monotonic() < end and app.poll() is None:
                if text in log():
                    return True
                time.sleep(0.05)
            sys.stderr.write(f"FAIL: not seen: {text}\n" + "\n".join(
                [ln for ln in log().splitlines() if "PresentDriver" not in ln][-30:]) + "\n")
            return False

        def start(**more):
            with open(log_path, "wb") as out:
                return subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                         "--verify=off", "--present"], env=dict(env, **more),
                                        stdout=out, stderr=subprocess.STDOUT,
                                        start_new_session=True)

        def said():
            return re.findall(r"CALL: (.*)", log())

        steps = [("a call rings", lambda n: mock.call(n, CALLER, 3), 1),
                 ("it is answered", lambda n: mock.call_state(n, 4), 2),
                 ("it ends", lambda n: mock.call_gone(n), 0),
                 ("another rings", lambda n: mock.call(n + 1, CALLER, 3), 1),
                 ("it is missed", lambda n: mock.call_gone(n + 1), 0),
                 ("one is made", lambda n: mock.call(n + 2, CALLER, 1, 2), 2),
                 ("that one ends", lambda n: mock.call_gone(n + 2), 0)]
        for run_no, (granted, caller) in enumerate(((0, CALLER), (-1, "nobody"))):
            log_path = os.path.join(work, f"app{run_no}.log")
            app = start(ACL_ALLOW_DEVICES="phone-state,calls-read" if granted == 0
                        else "phone-state")
            if not wait(f"CALL: ready {granted}", 60) or not wait("CALL: listener 0", 10):
                return 1
            time.sleep(0.5)
            for step, act, state in steps:
                before = len(said())
                act(10 * run_no + 1)
                want = told(state, caller if state == 1 else "nobody")
                end = time.monotonic() + 10
                while len(said()) < before + len(want) and time.monotonic() < end:
                    time.sleep(0.05)
                time.sleep(0.2)  # for one too many
                if sorted(said()[before:]) != want:
                    sys.stderr.write(f"FAIL: {step}\n  told   {sorted(said()[before:])}\n"
                                     f"  wanted {want}\n" + log()[-1500:] + "\n")
                    return 1
            if any(CALLER in ln for ln in log().splitlines() if "CALL: " not in ln):
                sys.stderr.write("FAIL: the number was logged\n")
                return 1
            # The launcher and the a4l under it.
            os.killpg(app.pid, signal.SIGTERM)
            app.wait(timeout=20)
            sys.stdout.write("ok: " + ("with" if granted == 0 else "without")
                             + " the permission to know who calls\n")
        # Without READ_PHONE_STATE (phone-state) an app made for Android 12 may not follow
        # calls: the callbacks are refused, and the broadcast does not come.
        log_path = os.path.join(work, "app2.log")
        app = start(ACL_ALLOW_DEVICES="")
        if not wait("CALL: denied Need android.permission.READ_PHONE_STATE", 60) \
                or not wait("CALL: ready -1", 10):
            return 1
        time.sleep(0.5)
        mock.call(31, CALLER, 3)
        time.sleep(2)
        mock.call_gone(31)
        if [ln for ln in said() if not ln.startswith(("denied", "ready"))]:
            sys.stderr.write(f"FAIL: told without the permission\n  {said()}\n")
            return 1
        os.killpg(app.pid, signal.SIGTERM)
        app.wait(timeout=20)
        sys.stdout.write("ok: without the permission to read the phone's state\n")
        sys.stdout.write("OK: an app follows the modem's calls\n")
        return 0
    finally:
        for proc in (app, mock.proc if mock else None, weston, daemon):
            stop(proc)
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
