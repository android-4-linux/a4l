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
#  - a broker with one (the permission store has a "yes" for it) keeps two whole received
#    messages, each in a file only the user reads, and not the part of one; it logs no text
#    or sender. It raises a desktop notification for each, which names the sender and
#    the app's desktop entry and holds no text, and closes none; a click on one has the
#    broker open that app, and nothing else does;
#  - the fixture, a messaging app, started after the broker has gone, is given the two as
#    SMS_DELIVER, oldest first, writes them to the SMS store, and the files are gone;
#  - started again with the same files back, as when the app heard a message the broker
#    kept as well, it is given none twice and the files are gone again.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston with its kiosk shell, a
# render node, dbus-daemon and python-dbusmock. Exits 77 (skip) where any of these is missing.
# The session bus is a private one too, with python-dbusmock as the notification daemon and
# as the permission store.
#
# Usage: run_sms_keeper_test.py <a4l> <android.jar> [<notification daemon stand-in>]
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

FROM, OTHER = "+15555550123", "+15555550199"
PACKAGE = "com.acl.smsstore"
NOTIFY = "org.freedesktop.Notifications"
STORE = "org.freedesktop.impl.portal.PermissionStore"
MOCK = "org.freedesktop.DBus.Mock"


def mock_service(bus, env, name, path):
    """python-dbusmock as `name` on the session bus of `env`. Returns (process, object)."""
    proc = subprocess.Popen([sys.executable, "-m", "dbusmock", name, path, name], env=env,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                            start_new_session=True)
    end = time.monotonic() + 20
    while not bus.name_has_owner(name):
        if proc.poll() is not None or time.monotonic() > end:
            raise RuntimeError("python-dbusmock did not start")
        time.sleep(0.05)
    return proc, bus.get_object(name, path, introspect=False)
TEXTS = ("not wanted", "kept one", "kept two", "only a part")
# In no log; a number's last digits, so as it is shown too.
PRIVATE = TEXTS + (FROM[-7:], OTHER[-7:], "555-0123", "555-0199")


class Broker:
    """`a4l broker` on a socket of its own, its log read as it comes."""

    def __init__(self, acl, work, env, idle):
        self.lines = []
        self.proc = subprocess.Popen(
            [acl, "broker", "--socket=" + os.path.join(work, "broker.sock"),
             f"--idle-exit={idle}"], env=env,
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
    if len(sys.argv) not in (3, 4):
        sys.stderr.write("usage: run_sms_keeper_test.py <a4l> <android.jar> [<stub>]\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    stub = sys.argv[3] if len(sys.argv) == 4 else None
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
    weston = app = daemon = mock = broker = session = None
    mocks = []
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
        package = PACKAGE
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

        # No default SMS app: the message is not read, and the broker leaves when it has
        # been idle, as it does with nothing to keep.
        broker = Broker(acl, work, bus_env, 3)
        if not broker.wait("modem backend: modemmanager"):
            return fail("the broker did not find the modem", broker.stop())
        time.sleep(1)  # the sink is set just after that line
        mock.sms(1, FROM, "not wanted", "2026-03-04T05:06:07Z")
        seen = broker.wait("the app may not read it")
        try:
            left = broker.proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            left = None
        log = broker.stop()
        broker = None
        if left != 0 or "no app for 3 s: leaving" not in log:
            return fail("an idle broker with no default SMS app did not leave", log)
        if not seen:
            return fail("a broker with no default SMS app did not leave a message unread", log)
        if kept():
            return fail("a broker with no default SMS app kept a message", log)

        # With one: each whole received message is kept, the part of one is not. The
        # store says who has the role; the notification daemon takes what the broker tells
        # the user.
        os.makedirs(os.path.join(work, "session"))
        session, session_address = start_bus(os.path.join(work, "session"))
        if session is None:
            return skip(session_address)
        session_env = dict(bus_env, DBUS_SESSION_BUS_ADDRESS=session_address)
        session_bus = dbus.bus.BusConnection(session_address)
        proc, notes = mock_service(session_bus, session_env, NOTIFY,
                                   "/org/freedesktop/Notifications")
        mocks.append(proc)
        proc_notes = proc
        notes.AddMethod(NOTIFY, "Notify", "susssasa{sv}i", "u",
                        "self.n = getattr(self, 'n', 0) + 1\n"
                        "ret = dbus.UInt32(self.n)", dbus_interface=MOCK)
        notes.AddMethod(NOTIFY, "CloseNotification", "u", "", "", dbus_interface=MOCK)
        proc, store = mock_service(session_bus, session_env, STORE,
                                   "/org/freedesktop/impl/portal/PermissionStore")
        mocks.append(proc)
        store.AddMethod(
            STORE, "Lookup", "ss", "a{sas}v",
            f"ret = (dbus.Dictionary({{'{PACKAGE}': dbus.Array(['yes'], signature='s'),"
            " 'com.acl.other': dbus.Array(['no'], signature='s')}, signature='sas'),"
            " dbus.Byte(0, variant_level=1)) if args == ['devices', 'sms-app'] else"
            " (dbus.Dictionary({}, signature='sas'), dbus.Byte(0, variant_level=1))",
            dbus_interface=MOCK)
        # `a4l open --notify`, a launcher entry's command, with no broker to ask: the user is
        # told on the desktop. Without the option only stderr says so.
        for option, want in (([], 0), (["--notify"], 1)):
            p = subprocess.run([acl, "open", PACKAGE, "--socket=" + os.path.join(work, "none"),
                                *option], env=session_env, capture_output=True, text=True,
                               timeout=30)
            shown = [c[2] for c in notes.GetCalls(dbus_interface=MOCK) if c[1] == "Notify"]
            if p.returncode != 1 or "open: no broker runs on" not in p.stderr \
                    or len(shown) != want:
                return fail(f"a4l open {option} with no broker: exit {p.returncode},"
                            f" {len(shown)} notifications", p.stderr)
        if str(shown[0][3]) != PACKAGE + " did not start" \
                or "no broker runs on" not in str(shown[0][4]):
            return fail("the notification does not say what did not start and why")
        notes.ClearCalls(dbus_interface=MOCK)
        # It stays past its idle time: a broker that left would hear no message, and
        # the socket that starts it again is not touched by one.
        broker = Broker(acl, work, session_env, 1)
        if not broker.wait("modem backend: modemmanager"):
            return fail("the broker did not find the modem", broker.stop())
        if not broker.wait("no app for 1 s: staying", seconds=6) or \
                broker.proc.poll() is not None:
            return fail("an idle broker with a default SMS app and a modem did not stay",
                        broker.stop())
        time.sleep(1)
        mock.sms(2, FROM, "kept one", "2026-03-04T05:06:09Z")
        mock.sms(3, FROM, "only a part", "2026-03-04T05:07:00Z", state=2)
        mock.sms(4, OTHER, "kept two", "2026-03-04T05:06:08Z")
        seen = broker.wait("an SMS is kept for the default SMS app", n=2)
        time.sleep(0.5)  # a third would be a part that was kept
        calls = notes.GetCalls(dbus_interface=MOCK)
        told = [c[2] for c in calls if c[1] == "Notify"]
        if any(c[1] == "CloseNotification" for c in calls):
            return fail("the broker closed a notification, which is the user's to do",
                        broker.stop())
        if not seen or len(kept()) != 2:
            return fail(f"the broker kept {len(kept())} messages of 2", broker.stop())
        # app, replaces, icon, summary, body, actions, hints, timeout.
        if len(told) != 2:
            return fail(f"{len(told)} notifications for two kept messages", broker.stop())
        if any(t in str(told) for t in TEXTS):
            return fail("a notification holds a message's text", broker.stop())
        first_note, second = told
        if (str(first_note[3]), int(first_note[1])) != ("Message from (555) 555-0123", 0):
            return fail("the first notification is not a new one that names the sender",
                        broker.stop())
        if (str(second[3]), int(second[1])) != ("Message from (555) 555-0199", 0):
            return fail("the second message has no notification of its own that names"
                        " its sender", broker.stop())
        if [str(a) for a in second[5]] != ["default", "Open"] or str(second[4]) != "":
            return fail("the notification's action or body is not as expected",
                        broker.stop())
        if int(first_note[7]) != 0 or int(second[7]) != 0:
            return fail("a notification is one the shell lets run out", broker.stop())
        if str(second[6].get("desktop-entry", "")) != PACKAGE:
            return fail("the notification does not name the SMS app's desktop entry",
                        broker.stop())
        # Nothing opens the app until the user clicks; then the broker is asked for it.
        # The fixture is not installed and was never run through this broker, so the
        # broker's answer to `a4l open` is that it does not know how to start it.
        answer = f"open: {PACKAGE} is not installed"
        if broker.count("the SMS notification was clicked") or broker.count(answer):
            return fail("the app was opened with no click on the notification",
                        broker.stop())
        notes.EmitSignal(NOTIFY, "ActionInvoked", "us",
                         dbus.Array([dbus.UInt32(2), dbus.String("default")], signature="v"),
                         dbus_interface=MOCK)
        clicked = broker.wait(f"the SMS notification was clicked: opening {PACKAGE}")
        asked = clicked and broker.wait(answer, seconds=10)
        log = broker.stop()
        broker = None
        if not clicked or not asked:
            return fail("a click on the notification did not have the broker open the"
                        " SMS app", log)
        if any(t in log for t in PRIVATE):
            return fail("the broker logged a message's text or its sender", log)
        if stat.S_IMODE(os.stat(kept_dir).st_mode) != 0o700:
            return fail("the directory of kept messages can be entered by others")
        if any(stat.S_IMODE(os.stat(f).st_mode) != 0o600 for f in kept()):
            return fail("a kept message can be read by others")
        if [n for n in os.listdir(kept_dir) if not n.endswith(".sms")]:
            return fail("a part-written file was left beside the kept messages")
        # A broker started with the session runs before the desktop has its notification
        # daemon. What it keeps until then is told when the daemon comes, once, and so is
        # what comes after the daemon was started again.
        if stub:
            stop(proc_notes)
            late_env = dict(session_env, XDG_DATA_HOME=os.path.join(work, "late"))
            broker = Broker(acl, work, late_env, 60)
            if not broker.wait("no org.freedesktop.Notifications"):
                return fail("the broker did not say that it waits for the daemon",
                            broker.stop())
            time.sleep(1)
            for n, (sender, shown_as) in enumerate((("+15555550177", "(555) 555-0177"),
                                                    ("+15555550188", "(555) 555-0188"))):
                had = broker.count("an SMS is kept for the default SMS app")
                mock.sms(5 + n, sender, "kept late", f"2026-03-04T05:1{n}:00Z")
                if not broker.wait("an SMS is kept for the default SMS app", n=had + 1):
                    return fail("a message was not kept with no daemon", broker.stop())
                time.sleep(0.5)
                out = os.path.join(work, f"stub{n}.log")
                with open(out, "w") as fh:
                    daemon_stub = subprocess.Popen([stub], env=late_env, stdout=fh,
                                                   start_new_session=True)
                mocks.append(daemon_stub)
                want = f"summary=Message from {shown_as} "
                end = time.monotonic() + 15
                while want not in open(out).read() and time.monotonic() < end:
                    time.sleep(0.1)
                time.sleep(1)  # one told twice would be here by now
                told = open(out).read()
                stop(daemon_stub)
                if told.count(want) != 1:
                    return fail(f"a message kept with no daemon was told {told.count(want)}"
                                " times when the daemon came", broker.stop())
                time.sleep(0.5)
            log = broker.stop()
            broker = None
            if any(t in log for t in ("kept late", "555-0177", "5550177", "5550188")):
                return fail("the broker logged a message's text or its sender", log)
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
        sys.stdout.write("OK: the broker keeps the SMS that come with a default SMS app,"
                         " tells the user, opens the app on a click, and reads none"
                         " without one; the app is given each once when it starts\n")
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
        for proc in mocks:
            stop(proc)
        stop(session)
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
