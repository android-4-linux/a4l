# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; pretend_modem.py, run_call_keeper_test.py. No GPL-3.0
# sources.
#
# a4l's modem code against the real ModemManager, where the other tests have python-dbusmock play
# it: the state, SMS both ways with a report, and calls. The modem is pretend_modem.py, so no
# message and no call leaves the machine, and ModemManager is one of the test's own, on a bus of
# its own, in a sandbox without the machine's devices.
#
# Exits 77 (skip) without ModemManager, bubblewrap, dbus-daemon or python-dbusmock (which plays
# the desktop's notifications).
#
# Usage: run_modem_real_test.py <a4l> <acl-modem-probe>
import os
import shutil
import subprocess
import sys
import tempfile
import time

from pretend_modem import AtModem, deliver, report, sandboxed
from run_call_keeper_test import Desktop, until
from run_notify_test import skip, start_bus, stop

MM, MM_PATH = "org.freedesktop.ModemManager1", "/org/freedesktop/ModemManager1"
FROM, TO, CALLER = "+15555550111", "+15555550122", "+15555550144"
TEXT, SENT = "hello from the pretend network", "sent by a4l"
HOME = ("MODEM: present=1 sim=5 service=0 roaming=0 type=13 signal=64 data=0 call=0 "
        "network=00101/Pretend Net sim-operator=00101/Test")


def main():
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_modem_real_test.py <a4l> <acl-modem-probe>\n")
        return 2
    acl, probe_exe = sys.argv[1:]
    try:
        import dbus
        import dbusmock  # noqa: F401
    except ImportError as e:
        return skip(f"{e.name} (python-dbusmock) not found")
    manager = shutil.which("ModemManager", path=os.environ.get("PATH", "") + ":/usr/sbin")
    if not manager:
        return skip("ModemManager not found")
    if not shutil.which("bwrap") or subprocess.run(
            ["bwrap", "--unshare-net", "--unshare-pid", "--ro-bind", "/", "/", "true"],
            capture_output=True).returncode != 0:
        return skip("bubblewrap not found, or it may not make a sandbox")
    work = tempfile.mkdtemp(prefix="a4l-modem-real-")
    procs = []

    def start(name, cmd, **kw):
        with open(os.path.join(work, name), "wb") as log:
            procs.append(subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT,
                                          start_new_session=True, **kw))
        return procs[-1]

    def said(name):
        with open(os.path.join(work, name), errors="replace") as fh:
            return fh.read()

    def state():
        return [ln for ln in said("probe").splitlines() if ln.startswith("MODEM: ")][-1:]

    try:
        daemon, address = start_bus(work)
        if daemon is None:
            return skip(address)
        procs.append(daemon)
        env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=address, DBUS_SESSION_BUS_ADDRESS=address,
                   GIO_USE_VFS="local")
        env.pop("ACL_MODEM_BACKEND", None)
        modem = AtModem()
        start("manager", sandboxed(work, modem.name, manager), env=env)
        bus = dbus.bus.BusConnection(address)

        def expect(what, test, limit=15):
            if until(test, limit):
                sys.stdout.write(f"ok: {what}\n")
                sys.stdout.flush()
                return
            logs = "".join(f"-- {n}\n{said(n)[-1500:]}\n" for n in
                           ("manager", "probe", "send", "keeper")
                           if os.path.exists(os.path.join(work, n)))
            raise AssertionError(f"{what}\n  calls {modem.calls}, {len(modem.sent)} sent\n{logs}")

        def at(path, iface):
            return dbus.Interface(bus.get_object(MM, path, introspect=False), iface)

        expect("ModemManager starts", lambda: bus.name_has_owner(MM))
        start("probe", [probe_exe, "170", "sms"], env=env)
        objects = at(MM_PATH, "org.freedesktop.DBus.ObjectManager").GetManagedObjects
        expect("it finds the modem", objects, 45)
        path = next(iter(objects()))
        expect("a4l sees it come", lambda: "present=1" in "".join(state()))
        at(path, MM + ".Modem").Enable(True, timeout=40)
        expect("the network, its name, its signal", lambda: state() == [HOME], 25)

        modem.store["1"] = deliver(FROM[1:], TEXT)
        modem.say('+CMTI: "ME",1')
        expect("an SMS that comes",
               lambda: f"SMS: number {len(FROM)} bytes, text {len(TEXT)} bytes" in said("probe"))
        env["ACL_MODEM_PROBE_SEND"] = "1"  # the modem is the pretend one above
        sender = start("send", [probe_exe, "40", "send", TO, SENT], env=env)
        expect("an SMS that goes", lambda: "SENT: id=1 result=0" in said("send"))
        if len(modem.sent) != 1 or not int(modem.sent[0][2:4], 16) & 0x20:
            raise AssertionError(f"sent {len(modem.sent)} times, or without asking for a report")
        pdu = report(1, TO[1:], 0)
        modem.say(f"+CDS: {len(pdu) // 2 - 1}\r\n{pdu}")
        expect("its report", lambda: "REPORT: id=1 status=0" in said("send"))
        stop(sender)

        desktop = Desktop(dbus, bus, env)
        procs.append(desktop.proc)
        listed = at(path, MM + ".Modem.Voice").ListCalls

        def call(n):
            return lambda: f" call={n} " in "".join(state())

        def keep():
            keeper = start("keeper", [acl, "call-keeper"], env=env, stdin=subprocess.PIPE)
            keeper.stdin.write(f"{TO}\nTest\n".encode())
            keeper.stdin.flush()
            return keeper

        keeper = keep()
        expect("a call is made", lambda: modem.calls)
        expect("a4l sees it", call(2))
        modem.calls[1][1] = 3
        time.sleep(1)
        modem.calls[1][1] = 0
        time.sleep(3)  # ModemManager asks every 2 s
        if keeper.poll() is not None or not modem.calls:
            raise AssertionError("the call did not go on after it was answered")
        desktop.press()
        expect("the button ends it", lambda: not modem.calls and keeper.poll() == 0)
        expect("ModemManager has no call left", lambda: not listed())
        expect("a4l sees that it ended", call(0))

        keeper = keep()
        expect("another call", lambda: modem.calls)
        modem.calls[1][1] = 0
        time.sleep(3)
        modem.calls.clear()
        modem.say("NO CARRIER")
        expect("the other side ends it", lambda: keeper.poll() == 0)

        keeper = keep()
        expect("a third call", lambda: modem.calls)
        keeper.stdin.close()
        expect("it ends with the app", lambda: not modem.calls and keeper.poll() == 0)
        expect("a4l sees that too", call(0))

        modem.calls[1] = [1, 4, CALLER]
        modem.say("RING")
        modem.say(f'+CLIP: "{CALLER}",145')
        expect("the phone rings", call(1))
        keeper = keep()
        expect("no call is made while it rings", lambda: keeper.poll() not in (None, 0))
        if len(modem.calls) != 1:
            raise AssertionError("the call that rang was touched")
        modem.calls.clear()
        modem.say("NO CARRIER")
        expect("it stops", call(0))
        told = said("probe") + said("send") + said("keeper")
        if any(private in told for private in ("555555", TEXT, SENT)):
            raise AssertionError("a number or a message was logged")
        sys.stdout.write("OK: a4l works with the real ModemManager\n")
        return 0
    except AssertionError as e:
        sys.stderr.write(f"FAIL: {e}\n")
        return 1
    finally:
        for proc in reversed(procs):
            stop(proc)
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
