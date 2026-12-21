# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness, after run_modem_app_test.py;
# tests/fixtures/call_make/Main.java; Android's public TelephonyManager documentation.
# No GPL-3.0 sources.
#
# An app makes calls by the host's modem, when the user lets it. The fixture is refused an
# emergency number, a short one, a code and what is no phone number; it then makes a call with
# placeCall, is refused a second at the same time, ends it, answers one that rings with
# acceptRingingCall and ends that, and makes one with ACTION_CALL.
# During that one the app is killed (SIGKILL), and the call is to end all the same. A second
# run, without the permission, gets a SecurityException either way and calls nobody.
# run_modem_test.py and run_call_keeper_test.py play ModemManager and the desktop's
# notifications. a4l's own log holds no number.
#
# Needs a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node, a Wayland
# compositor, dbus-daemon and python-dbusmock. It starts a headless Weston on its own socket
# unless ACL_TEST_WAYLAND_DISPLAY names one. Exits 77 (skip) where any of these is missing.
#
# Usage: run_call_make_app_test.py <a4l> <android.jar>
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

from run_call_keeper_test import Desktop, until
from run_modem_test import Mock
from run_notify_test import first, skip, start_bus, start_weston, stop

PACKAGE = "com.acl.callmake"
TO = "+15555550100"


def main():
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_call_make_app_test.py <a4l> <android.jar>\n")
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
    work = tempfile.mkdtemp(prefix="a4l-call-make-")
    weston = daemon = app = mock = desktop = None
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
             os.path.join(fixtures, "call_make/Main.java")])
        run([d8, "--min-api", "26", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(
                utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main",
                permissions=["android.permission.CALL_PHONE",
                             "android.permission.ANSWER_PHONE_CALLS"]))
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
                   DBUS_SESSION_BUS_ADDRESS=address,
                   WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="120", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_AUDIO="null",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        env.pop("ACL_MODEM_BACKEND", None)
        env.pop("ACL_ALLOW_DEVICES", None)
        mock = Mock(dbus, dbus.bus.BusConnection(address), env)
        mock.plug_in(state=8, lock=1, registration=1)
        mock.makes_calls()
        desktop = Desktop(dbus, dbus.bus.BusConnection(address), env)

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

        def fail(why):
            sys.stderr.write(f"FAIL: {why}\n  calls {mock.made()}\n  shown {desktop.shown()}\n"
                             + "\n".join([ln for ln in log().splitlines()
                                          if "PresentDriver" not in ln][-25:]) + "\n")
            return 1

        app = start(ACL_ALLOW_DEVICES="calls-make,phone-state")
        if not wait("MAKE: answer me", 60):
            return fail("the app did not make its first call")
        mock.call(5, "+15555550123", 3, answerable=True)
        if not wait("MAKE: calls again", 60):
            return fail("the app did not answer, or make its second call")
        said = re.findall(r"MAKE: (.*)", log())
        if said != ["feature true", "nothing to end false", "calls", "ends true", "answer me",
                    "answers, in call true", "ends true", "calls again"]:
            return fail(f"the app said {said}")
        if mock.made() != ([TO, TO], [102]) or log().count("a call was refused") != 6:
            return fail("not the calls that were asked for")
        if "no call was answered: none rings" not in log():
            return fail("an answer with no call that rings was not left alone")
        sys.stdout.write("ok: calls are made, one is answered, all are ended, and others "
                         "refused\n")
        # The a4l that has the app, as it would go by a crash.
        pids = [int(p) for p in os.listdir("/proc") if p.isdigit()]
        for pid in pids:
            try:
                with open(f"/proc/{pid}/cmdline", "rb") as fh:
                    args = fh.read().split(b"\0")
            except OSError:
                continue
            if args[0] == PACKAGE.encode():
                os.kill(pid, signal.SIGKILL)
        if not until(lambda: mock.made()[1] == []):
            return fail("the call went on without the app")
        if not until(lambda: desktop.shown()[-1] == "closed"):
            return fail("the notification stayed")
        sys.stdout.write("ok: the call ends when the app is killed\n")
        if any("555555" in ln for ln in log().splitlines()):
            return fail("a number was logged")
        stop(app)

        log_path = os.path.join(work, "denied.log")
        app = start()
        if not wait("MAKE: nor by ACTION_CALL", 15):
            return fail("an app without the permission")
        if mock.made()[0] != [TO, TO]:
            return fail("an app without the permission made a call")
        sys.stdout.write("ok: without the permission, no call is made\n")
        sys.stdout.write("OK: an app makes calls when the user lets it\n")
        return 0
    finally:
        for proc in (app, desktop.proc if desktop else None, mock.proc if mock else None,
                     weston, daemon):
            stop(proc)
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
