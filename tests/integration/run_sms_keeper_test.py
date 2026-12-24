# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test (#695). No GPL-3.0 sources.
#
# The SMS that come while the default SMS app does not run. An app hears of a message only
# while it runs, and on a phone another program takes the message from ModemManager before
# the app next starts: Google Messages on a PinePhone Pro listed a text sent while it was
# open and none sent while it was closed. The broker listens too and keeps each message in
# a file of the user's; the app with the SMS role is given them when it starts.
#
# A modem (python-dbusmock's ModemManager) announces messages and holds none for a list:
#  - a broker with no default SMS app (nothing allowed) reads none and keeps none;
#  - a broker with one (ACL_ALLOW_DEVICES=sms-app) keeps two whole received messages, each
#    in a file only the user reads, and not the part of one; it logs no text or sender;
#  - the fixture, a messaging app, started after the broker has gone, is given the two as
#    SMS_DELIVER, oldest first, writes them to the SMS store, and the files are gone;
#  - started again with the same files back, as when the app heard a message the broker
#    kept as well, it is given none twice and the files are gone again.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston with its kiosk shell, a
# render node, dbus-daemon and python-dbusmock. Exits 77 (skip) where any of these is missing.
#
# Usage: run_sms_keeper_test.py <a4l> <android.jar>
import glob
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import threading
import time

from run_gl_surfaceview_test import first, start_weston
from run_modem_test import Mock, locked
from run_notify_test import start_bus, stop
from run_video_plane_test import skip

FROM, OTHER = "+15550123", "+15550199"
PRIVATE = ("not wanted", "kept one", "kept two", "only a part", FROM[1:], OTHER[1:])


class Broker:
    """`a4l broker` on a socket of its own, its log read as it comes."""

    def __init__(self, acl, work, env):
        self.lines = []
        self.proc = subprocess.Popen(
            [acl, "broker", "--socket=" + os.path.join(work, "broker.sock")], env=env,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()

    def _read(self):
        for line in self.proc.stdout:
            self.lines.append(line)

    def count(self, text):
        return sum(text in line for line in list(self.lines))

    def wait(self, text, n=1, seconds=15):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            if self.count(text) >= n:
                return True
            time.sleep(0.05)
        return False

    def stop(self):
        stop(self.proc)
        self.reader.join(timeout=5)
        return "".join(self.lines)


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_sms_keeper_test.py <a4l> <android.jar>\n")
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
    work = tempfile.mkdtemp(prefix="a4l-sms-keeper-")
    weston = app = daemon = mock = broker = None
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "sms_store/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        package = "com.acl.smsstore"
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(
                utf8=True, package=package, launcher=f"{package}.Main",
                permissions=["android.permission." + p for p in (
                    "READ_SMS", "SEND_SMS", "RECEIVE_SMS", "READ_PHONE_STATE", "CALL_PHONE")],
                receivers=[(f"{package}.Main$Deliver",
                            ["android.provider.Telephony.SMS_DELIVER"],
                            {"exported": True,
                             "permission": "android.permission.BROADCAST_SMS"})]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "smsstore.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        # The private bus is the system bus, where ModemManager is, and nothing else.
        daemon, address = start_bus(work)
        if daemon is None:
            return skip(address)
        data = os.path.join(work, "data")
        bus_env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=address,
                       DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent", XDG_DATA_HOME=data,
                       XDG_CACHE_HOME=os.path.join(work, "cache"))
        for name in ("ACL_MODEM_BACKEND", "ACL_ALLOW_DEVICES", "ACL_BROKER",
                     "ACL_PACKAGES_DIR"):
            bus_env.pop(name, None)
        mock = Mock(dbus, dbus.bus.BusConnection(address), bus_env)
        locked(mock)  # a modem with a SIM in it
        kept_dir = os.path.join(data, "a4l/telephony/kept")

        def kept():
            return sorted(glob.glob(os.path.join(kept_dir, "*.sms")))

        def fail(why, log=""):
            sys.stderr.write(f"FAIL: {why}\n{log[-6000:]}\n")
            return 1

        # No default SMS app: the message is not read.
        broker = Broker(acl, work, bus_env)
        if not broker.wait("modem backend: modemmanager"):
            return fail("the broker did not find the modem", broker.stop())
        time.sleep(1)  # the sink is set just after that line
        mock.sms(1, FROM, "not wanted", "2026-03-04T05:06:07Z")
        seen = broker.wait("the app may not read it")
        log = broker.stop()
        broker = None
        if not seen:
            return fail("a broker with no default SMS app did not leave a message unread", log)
        if kept():
            return fail("a broker with no default SMS app kept a message", log)

        # With one: each whole received message is kept, the part of one is not.
        broker = Broker(acl, work, dict(bus_env, ACL_ALLOW_DEVICES="sms-app"))
        if not broker.wait("modem backend: modemmanager"):
            return fail("the broker did not find the modem", broker.stop())
        time.sleep(1)
        mock.sms(2, FROM, "kept one", "2026-03-04T05:06:09Z")
        mock.sms(3, FROM, "only a part", "2026-03-04T05:07:00Z", state=2)
        mock.sms(4, OTHER, "kept two", "2026-03-04T05:06:08Z")
        seen = broker.wait("an SMS is kept for the default SMS app", n=2)
        time.sleep(0.5)  # a third would be a part that was kept
        log = broker.stop()
        broker = None
        if not seen or len(kept()) != 2:
            return fail(f"the broker kept {len(kept())} messages of 2", log)
        if any(t in log for t in PRIVATE):
            return fail("the broker logged a message's text or its sender", log)
        if stat.S_IMODE(os.stat(kept_dir).st_mode) != 0o700:
            return fail("the directory of kept messages can be entered by others")
        if any(stat.S_IMODE(os.stat(f).st_mode) != 0o600 for f in kept()):
            return fail("a kept message can be read by others")
        if [n for n in os.listdir(kept_dir) if not n.endswith(".sms")]:
            return fail("a part-written file was left beside the kept messages")
        aside = os.path.join(work, "aside")
        shutil.copytree(kept_dir, aside)

        # 1772600768000 is 2026-03-04T05:06:08Z.
        INBOX = ("inbox n=2 [address={1}|body=kept two|date=1772600768000|read={2}|seen=0|type=1]"
                 " [address={0}|body=kept one|date=1772600769000|read={2}|seen=0|type=1]")
        for again in (False, True):
            if again:  # the app heard them itself, and the broker kept them too
                for f in os.listdir(aside):
                    shutil.copy2(os.path.join(aside, f), kept_dir)
            env = dict(bus_env, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                       ACL_PRESENT_GPU="1", ACL_IDLE_GATE="0", ACL_ALLOW_DEVICES="sms-app")
            app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                    "--verify=off", "--present"], env=env,
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                   errors="replace", start_new_session=True)
            deadline = time.monotonic() + 90
            lines = []
            for line in app.stdout:
                lines.append(line)
                if "SMSSTORE: done" in line or time.monotonic() > deadline:
                    break
            out = "".join(lines)
            if app.poll() == 77:
                return skip("run-apk.sh (vendored framework not built)", out[-2000:])
            os.killpg(app.pid, 15)
            app.wait(timeout=10)
            own = [line.split("SMSSTORE: ", 1)[1].rstrip("\n") for line in lines
                   if "SMSSTORE: " in line]
            which = "the second start" if again else "the first start"
            for line in lines:
                if "SMSSTORE: " not in line and any(t in line for t in PRIVATE):
                    return fail("a4l logged a message's text or its sender: " + line)
            if "done" not in own or any(o.startswith("FAIL") for o in own):
                return fail(f"{which}: the fixture did not finish", "\n".join(own) + out)
            want = INBOX.format(FROM, OTHER, "1" if again else "0")
            if want not in own:
                return fail(f"{which}: the kept messages are not in the inbox once, oldest"
                            f" first; expected: {want}", "\n".join(own) + out)
            if kept():
                return fail(f"{which}: a message that was given is still kept", out)
        sys.stdout.write("OK: the broker keeps the SMS that come with a default SMS app and"
                         " reads none without; the app is given each once when it starts\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        if broker is not None:
            broker.stop()
        if mock is not None:
            try:
                mock.stop()
            except Exception:  # noqa: BLE001
                pass
        stop(daemon)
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
