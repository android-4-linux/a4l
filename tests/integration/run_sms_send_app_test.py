# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness, after run_modem_app_test.py;
# tests/fixtures/sms_send/Main.java; Android's public SmsManager documentation.
# No GPL-3.0 sources.
#
# An app sends SMS by the host's modem, when the user lets it. The fixture sends a plain
# message, one whose delivery is reported later, a long one in parts, one that the network
# refuses, one to a short number, one to no number and one with data, and then more than 30 in a
# minute. Each result is to reach the app, with the result code of the PendingIntent it gave,
# and the pretend ModemManager of run_modem_test.py is to have been given what the app sent,
# once, and nothing that was refused. A second run, without the permission, gets a
# SecurityException and sends nothing. a4l's own log holds no number and no text.
#
# Needs a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node, a Wayland
# compositor, dbus-daemon and python-dbusmock. It starts a headless Weston on its own socket
# unless ACL_TEST_WAYLAND_DISPLAY names one. Exits 77 (skip) where any of these is missing.
#
# Usage: run_sms_send_app_test.py <a4l> <android.jar>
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

PACKAGE = "com.acl.smssend"
DELIVERED = "com.acl.smssend.DELIVERED"
TO, FAILS = "+15555550100", "+15555550199"
LONG = "".join(f"part {i} " for i in range(50))
OK, GENERIC, LIMIT, SHORT, ARGUMENTS, UNSUPPORTED = -1, 1, 5, 7, 11, 24  # SmsManager.RESULT_*
SENT = [f"plain result={OK}", f"later result={OK}", f"part0 result={OK}", f"part1 result={OK}",
        f"part2 result={OK}", f"failing result={GENERIC}", f"short result={SHORT}",
        f"words result={ARGUMENTS}", f"data result={UNSUPPORTED}",
        f"one too many result={LIMIT}"]


def main():
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_sms_send_app_test.py <a4l> <android.jar>\n")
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
    work = tempfile.mkdtemp(prefix="a4l-sms-send-app-")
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
             os.path.join(fixtures, "sms_send/Main.java")])
        run([d8, "--min-api", "26", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(
                utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main",
                permissions=["android.permission.SEND_SMS"],
                receivers=[(f"{PACKAGE}.Main$Delivered", [DELIVERED], {"exported": False})]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "sms.apk")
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
        mock.sends()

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

        def private(text):
            """A number or a text in a line that is not the app's own."""
            return [ln for ln in text.splitlines() if "SEND: " not in ln and any(
                w in ln for w in ("555555", "12345", "plain one", "reported later", "part 0",
                                  "one fails", "paid service", "one of many"))]

        app = start(ACL_ALLOW_DEVICES="sms-send")
        if not wait("SEND: done", 60):
            return 1
        # Those without an intent may still be on their way.
        end = time.monotonic() + 10
        while len(mock.created()[0]) < 28 and time.monotonic() < end:
            time.sleep(0.1)
        mock.report(2001, "5555550100", 2, 0x46)
        if not wait("SEND: delivered later", 10):
            return 1
        text = log()
        got = re.findall(r"SEND: sent (.*)", text)
        delivered = re.findall(r"SEND: (delivered .*)", text)
        if got != SENT or delivered != [
                f"delivered plain result={OK} report=true status=0",
                f"delivered later result={OK} report=true status=70"]:
            sys.stderr.write(f"FAIL: the app was told {got} and {delivered}\n")
            return 1
        sys.stdout.write("ok: each result and each report reaches the app\n")
        made, deleted = mock.created()
        asked = [{"number": TO, "text": "a plain one", "delivery-report-request": True},
                 {"number": "5555550100", "text": "reported later \U0001F600",
                  "delivery-report-request": True},
                 {"number": TO, "text": LONG},
                 {"number": FAILS, "text": "this one fails", "delivery-report-request": True}]
        asked += [{"number": TO, "text": "one of many"}] * (30 - 6)
        if made != asked or deleted != len(made):
            sys.stderr.write(f"FAIL: {len(made)} made, {deleted} deleted; first {made[:5]}\n")
            return 1
        sys.stdout.write("ok: the modem was given each message once, 30 SMS in all\n")
        if private(text):
            sys.stderr.write("FAIL: logged:\n" + "\n".join(private(text)) + "\n")
            return 1
        # The launcher and the a4l under it.
        os.killpg(app.pid, signal.SIGTERM)
        app.wait(timeout=20)

        log_path = os.path.join(work, "denied.log")
        app = start()
        if not wait("SEND: ", 60):
            return 1
        if "SEND: not allowed" not in log() or len(mock.created()[0]) != len(made):
            sys.stderr.write("FAIL: an app without the permission sent\n")
            return 1
        sys.stdout.write("ok: without the permission, nothing is sent\n")
        sys.stdout.write("OK: an app sends SMS when the user lets it\n")
        return 0
    finally:
        for proc in (app, mock.proc if mock else None, weston, daemon):
            stop(proc)
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
