# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness, after run_modem_app_test.py;
# tests/fixtures/sms/Main.java; Android's public Telephony.Sms.Intents documentation.
# No GPL-3.0 sources.
#
# An app receives the SMS that the host's modem receives, when the user lets it. The fixture has
# a receiver it registers and one in its manifest; run_modem_test.py's pretend ModemManager
# sends a plain message, others with an emoji, with accents, longer than one SMS in either
# alphabet, from a name and from a short number, with other forms of the time, and one that
# comes in parts. What Android's SmsMessage reads from the broadcast is to be what was sent. A
# second run, without the permission, is told nothing. a4l's own log holds no number and no text.
#
# Needs a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node, a Wayland
# compositor, dbus-daemon and python-dbusmock. It starts a headless Weston on its own socket
# unless ACL_TEST_WAYLAND_DISPLAY names one. Exits 77 (skip) where any of these is missing.
#
# Usage: run_sms_app_test.py <a4l> <android.jar>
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

PACKAGE = "com.acl.sms"
RECEIVED = "android.provider.Telephony.SMS_RECEIVED"
FROM = "+15555550100"
WHEN, MILLIS = "2026-12-17T21:30:05-08", 1797571805000
# (what it is, sender, text, time, the SMS it takes)
MESSAGES = [
    ("plain", FROM, "Your code is 123456", WHEN, 1),
    ("an emoji", FROM, "See you \U0001F600", WHEN, 1),
    ("the GSM alphabet's accents and escapes", FROM, "\u00fc\u00f1 {5\u20ac}", WHEN, 1),
    ("160 letters", FROM, "x" * 160, WHEN, 1),
    ("161 letters", FROM, "x" * 161, WHEN, 2),
    ("a pair of septets at the cut", FROM, "x" * 152 + "\u20ac" + "y" * 50, WHEN, 2),
    ("70 letters of another alphabet", FROM, "\u0416" * 70, WHEN, 1),
    ("an emoji at the cut", FROM, "\u0416" * 66 + "\U0001F600" + "\u0416" * 30, WHEN, 2),
    ("from a name", "a4l Test", "hello", WHEN, 1),
    ("from a short number", "12345", "hello", WHEN, 1),
    ("a zone with minutes", FROM, "hello", "2026-12-18T11:00:05+05:30", 1),
    ("a time in UTC", FROM, "hello", "2026-12-18T05:30:05Z", 1),
]


def wanted(number, text, parts):
    data = base64.b64encode(text.encode()).decode()
    return f"parts={parts} from={number} time={MILLIS} text={data}"


def main():
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_sms_app_test.py <a4l> <android.jar>\n")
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
    work = tempfile.mkdtemp(prefix="a4l-sms-app-")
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
             os.path.join(fixtures, "sms/Main.java")])
        run([d8, "--min-api", "26", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(
                utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main",
                permissions=["android.permission.RECEIVE_SMS"],
                receivers=[(f"{PACKAGE}.Main$Declared", [RECEIVED], {"exported": True})]))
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
            return [ln for ln in text.splitlines() if "SMS: " not in ln
                    and any(w in ln for w in (FROM, "123456", "a4l Test", "hello", "See you"))]

        number = 0
        app = start(ACL_ALLOW_DEVICES="sms-read")
        if not wait("SMS: ready 0", 90) or not wait("modem backend: modemmanager", 10):
            return 1
        time.sleep(0.5)  # for the sink, set just after that line
        for what, sender, text, when, parts in MESSAGES:
            number += 1
            mock.sms(number, sender, text, when)
            for who in ("registered", "declared"):
                if not wait(f"SMS: {who} {wanted(sender, text, parts)}", 10):
                    sys.stderr.write(f"FAIL: {what}\n")
                    return 1
            sys.stdout.write(f"ok: {what}\n")
        number += 1
        mock.sms(number, FROM, "only a", WHEN, state=2)
        mock.sms_whole(number, "only a part, then all")
        if not wait("SMS: declared " + wanted(FROM, "only a part, then all", 1), 10):
            return 1
        sys.stdout.write("ok: one that comes in parts\n")
        got = re.findall(r"SMS: (?:registered|declared) ", log())
        if len(got) != 2 * (len(MESSAGES) + 1) or private(log()):
            sys.stderr.write(f"FAIL: told {len(got)} times, and logged:\n"
                             + "\n".join(private(log())) + "\n")
            return 1
        # The launcher and the a4l under it: one left running would be told of the next too.
        os.killpg(app.pid, signal.SIGTERM)
        app.wait(timeout=20)
        for _ in range(200):
            try:
                os.killpg(app.pid, 0)
            except ProcessLookupError:
                break
            time.sleep(0.1)
        else:
            sys.stderr.write("FAIL: the first run did not end\n")
            return 1

        log_path = os.path.join(work, "denied.log")
        app = start()
        if not wait("SMS: ready -1", 90) or not wait("modem backend: modemmanager", 10):
            return 1
        time.sleep(0.5)
        number += 1
        mock.sms(number, FROM, "hello", WHEN)
        if not wait("an SMS came; the app may not read it", 10):
            return 1
        time.sleep(0.5)
        if re.search(r"SMS: (registered|declared)", log()) or private(log()):
            sys.stderr.write("FAIL: an app without the permission was told, or it was logged\n"
                             + "\n".join([ln for ln in log().splitlines()
                                          if "SMS" in ln or ln in private(log())]) + "\n")
            return 1
        sys.stdout.write("ok: without the permission, nothing\n")
        sys.stdout.write("OK: an app receives SMS when the user lets it\n")
        return 0
    finally:
        for proc in (app, mock.proc if mock else None, weston, daemon):
            stop(proc)
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
