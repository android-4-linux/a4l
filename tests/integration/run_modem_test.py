# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; the ModemManager D-Bus API reference;
# python-dbusmock's documented interface (run as a separate program, not copied).
# No GPL-3.0 sources.
#
# svc/modem follows a modem that comes and goes. python-dbusmock stands in for ModemManager on
# a private bus, and acl-modem-probe prints what an app would see. The steps: no modem, a modem
# that waits for its PIN, home network, a weaker signal, roaming, no network, unplugged, plugged
# in again, ModemManager stopped, ModemManager started again.
#
# The mock's SIM holds an IMSI and an ICCID. Neither may be printed.
#
# Exits 77 (skip) without dbus-daemon or python-dbusmock.
#
# Usage: run_modem_test.py <acl-modem-probe>
import os
import queue
import shutil
import subprocess
import sys
import tempfile
import threading
import time

from run_notify_test import skip, start_bus, stop

BUS_NAME = "org.freedesktop.ModemManager1"
ROOT = "/org/freedesktop/ModemManager1"
MODEM_PATH = ROOT + "/Modem/0"
SIM_PATH = ROOT + "/SIM/0"
MODEM = BUS_NAME + ".Modem"
GPP = MODEM + ".Modem3gpp"
SIM = BUS_NAME + ".Sim"
SMS = BUS_NAME + ".Sms"
MESSAGING = MODEM + ".Messaging"
VOICE = MODEM + ".Voice"
CALL = BUS_NAME + ".Call"
SENT_AT = "2026-12-17T21:30:05-08"
MANAGER = "org.freedesktop.DBus.ObjectManager"
MOCK = "org.freedesktop.DBus.Mock"
CALLER = "+15555550100"
IMSI, ICCID = "001019999999999", "8901999999999999999"

ABSENT = ("MODEM: present=0 sim=1 service=1 roaming=0 type=0 signal=0 data=0 call=0 "
          "network=/ sim-operator=/")


def line(sim, service, roaming, kind, signal, network, data=0, call=0):
    return (f"MODEM: present=1 sim={sim} service={service} roaming={roaming} type={kind} "
            f"signal={signal} data={data} call={call} network={network} sim-operator=00101/Home")


class Mock:
    """ModemManager as python-dbusmock plays it, over the bus at `address`."""

    def __init__(self, dbus, bus, env):
        self.dbus, self.bus = dbus, bus
        self.proc = subprocess.Popen(
            [sys.executable, "-m", "dbusmock", "--system", BUS_NAME, ROOT, BUS_NAME],
            env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            start_new_session=True)
        end = time.monotonic() + 20
        while not bus.name_has_owner(BUS_NAME):
            if self.proc.poll() is not None or time.monotonic() > end:
                raise RuntimeError("python-dbusmock did not start")
            time.sleep(0.05)
        # As ModemManager does, the modem is listed and its SIM is not.
        self.at(ROOT).AddMethod(
            MANAGER, "GetManagedObjects", "", "a{oa{sa{sv}}}",
            "ret = {dbus.ObjectPath(k): objects[k].props for k in objects"
            f" if k.startswith('{ROOT}/Modem/')}}", dbus_interface=MOCK)

    def at(self, path):
        return self.bus.get_object(BUS_NAME, path, introspect=False)

    def plug_in(self, state, lock, registration=0):
        d = self.dbus
        self.at(ROOT).AddObject(SIM_PATH, SIM, d.Dictionary({
            "Imsi": d.String(IMSI), "SimIdentifier": d.String(ICCID),
            "OperatorIdentifier": d.String("00101"), "OperatorName": d.String("Home"),
        }, signature="sv"), d.Array([], signature="(ssss)"), dbus_interface=MOCK)
        modem = d.Dictionary({
            "State": d.Int32(state), "StateFailedReason": d.UInt32(0),
            "UnlockRequired": d.UInt32(lock), "AccessTechnologies": d.UInt32(0),
            "SignalQuality": d.Struct((d.UInt32(0), d.Boolean(True)), signature="ub"),
            "Sim": d.ObjectPath(SIM_PATH),
        }, signature="sv")
        gpp = d.Dictionary({
            "Imei": d.String("doesnotmatter"), "RegistrationState": d.UInt32(registration),
            "OperatorCode": d.String(""), "OperatorName": d.String(""),
        }, signature="sv")
        self.at(ROOT).AddObject(MODEM_PATH, MODEM, modem, d.Array([], signature="(ssss)"),
                                dbus_interface=MOCK)
        self.at(MODEM_PATH).AddProperties(GPP, gpp, dbus_interface=MOCK)
        self.calls = []
        self.at(MODEM_PATH).AddProperties(VOICE, d.Dictionary(
            {"Calls": d.Array([], signature="o")}, signature="sv"), dbus_interface=MOCK)
        self.at(ROOT).EmitSignal(
            MANAGER, "InterfacesAdded", "oa{sa{sv}}",
            d.Array([d.ObjectPath(MODEM_PATH),
                     d.Dictionary({MODEM: modem, GPP: gpp}, signature="sa{sv}")],
                    signature="v"), dbus_interface=MOCK)

    def unplug(self):
        d = self.dbus
        for path in (MODEM_PATH, SIM_PATH):
            self.at(ROOT).RemoveObject(path, dbus_interface=MOCK)
        self.at(ROOT).EmitSignal(
            MANAGER, "InterfacesRemoved", "oas",
            d.Array([d.ObjectPath(MODEM_PATH), d.Array([MODEM, GPP], signature="s")],
                    signature="v"), dbus_interface=MOCK)

    def modem(self, **props):
        self.change(MODEM, props)

    def network(self, **props):
        self.change(GPP, props)

    def change(self, iface, props):
        self.at(MODEM_PATH).UpdateProperties(
            iface, self.dbus.Dictionary(props, signature="sv"), dbus_interface=MOCK)

    def signal(self, percent):
        d = self.dbus
        # By Set: UpdateProperties does not take a struct in dbusmock 0.31, Ubuntu 24.04's.
        self.at(MODEM_PATH).Set(
            MODEM, "SignalQuality",
            d.Struct((d.UInt32(percent), d.Boolean(True)), signature="ub"),
            dbus_interface="org.freedesktop.DBus.Properties")

    def makes_calls(self):
        """The modem makes calls. One to a number that ends in 99 cannot be started, and one to
        a number that ends in 88 is not ended until the third time."""
        start = f'''
if str(self.props["{CALL}"]["Number"]).endswith("99"):
    raise dbus.exceptions.DBusException(
        "not to " + self.props["{CALL}"]["Number"],
        name="org.freedesktop.ModemManager1.Error.Core.Failed")
self.UpdateProperties("{CALL}", {{"State": dbus.Int32(1)}})
'''
        hang_up = f'''
self.tries = getattr(self, "tries", 0) + 1
if str(self.props["{CALL}"]["Number"]).endswith("88") and self.tries < 3:
    raise dbus.exceptions.DBusException(
        "not yet", name="org.freedesktop.ModemManager1.Error.Core.Failed")
self.UpdateProperties("{CALL}", {{"State": dbus.Int32(7)}})
'''
        create = f'''
if str(args[0]["number"]).endswith("77"):
    raise dbus.exceptions.DBusException(
        "not you", name="org.freedesktop.ModemManager1.Error.Core.Unauthorized")
self.made = getattr(self, "made", 0) + 1
ret = dbus.ObjectPath("{ROOT}/Call/" + str(100 + self.made))
self.AddObject(ret, "{CALL}", {{
    "State": dbus.Int32(0), "Direction": dbus.Int32(2), "Number": args[0]["number"]}},
    [("Start", "", "", {start!r}), ("Hangup", "", "", {hang_up!r})])
self.Set("{VOICE}", "Calls", dbus.Array(
    list(self.props["{VOICE}"]["Calls"]) + [ret], signature="o"))
'''
        delete = f'''
call = objects[args[0]]
if call.props["{CALL}"]["State"] != 7 and str(call.props["{CALL}"]["Number"]).endswith("88"):
    raise dbus.exceptions.DBusException(
        "not yet", name="org.freedesktop.ModemManager1.Error.Core.Failed")
self.RemoveObject(args[0])
self.Set("{VOICE}", "Calls", dbus.Array(
    [p for p in self.props["{VOICE}"]["Calls"] if p != args[0]], signature="o"))
'''
        modem = self.at(MODEM_PATH)
        modem.AddMethod(VOICE, "CreateCall", "a{sv}", "o", create, dbus_interface=MOCK)
        modem.AddMethod(VOICE, "DeleteCall", "o", "", delete, dbus_interface=MOCK)

    def made(self):
        """The numbers that were called, and the calls there are."""
        modem = self.at(MODEM_PATH)
        calls = modem.GetCalls(dbus_interface=MOCK)
        there = modem.Get(VOICE, "Calls", dbus_interface="org.freedesktop.DBus.Properties")
        return ([str(c[2][0]["number"]) for c in calls if c[1] == "CreateCall"],
                [int(p.rsplit("/", 1)[1]) for p in there])

    def call(self, n, number, state, direction=1, answerable=False):
        """Call `n` is there, an incoming one (direction 1) or one made here (2). One that
        is answerable takes Accept and Hangup."""
        d = self.dbus
        path = d.ObjectPath(f"{ROOT}/Call/{n}")
        to = 'self.UpdateProperties("%s", {"State": dbus.Int32(%d)})'
        methods = [("Accept", "", "", to % (CALL, 4)),
                   ("Hangup", "", "", to % (CALL, 7))] if answerable else []
        self.at(ROOT).AddObject(path, CALL, d.Dictionary({
            "State": d.Int32(state), "Direction": d.Int32(direction),
            "Number": d.String(number)}, signature="sv"),
            d.Array(methods, signature="(ssss)"), dbus_interface=MOCK)
        self.calls.append(path)
        self.list_calls("CallAdded", path)

    def state_of(self, n):
        return int(self.at(f"{ROOT}/Call/{n}").Get(
            CALL, "State", dbus_interface="org.freedesktop.DBus.Properties"))

    def call_state(self, n, state):
        d = self.dbus
        self.at(f"{ROOT}/Call/{n}").UpdateProperties(
            CALL, d.Dictionary({"State": d.Int32(state)}, signature="sv"), dbus_interface=MOCK)

    def call_gone(self, n):
        path = self.dbus.ObjectPath(f"{ROOT}/Call/{n}")
        self.calls.remove(path)
        self.at(ROOT).RemoveObject(path, dbus_interface=MOCK)
        self.list_calls("CallDeleted", path)

    def list_calls(self, signal, path):
        d = self.dbus
        self.at(MODEM_PATH).Set(VOICE, "Calls", d.Array(self.calls, signature="o"),
                                dbus_interface="org.freedesktop.DBus.Properties")
        self.at(MODEM_PATH).EmitSignal(VOICE, signal, "o", d.Array([path], signature="v"),
                                       dbus_interface=MOCK)

    def sms(self, n, number, text, time, state=3, kind=1, received=True):
        """Message `n` is announced: complete (state 3) or in part (2), a received one (kind 1)
        or a report (3), from the network or made on this host."""
        d = self.dbus
        path = f"{ROOT}/SMS/{n}"
        self.at(ROOT).AddObject(path, SMS, d.Dictionary({
            "State": d.UInt32(state), "PduType": d.UInt32(kind), "Number": d.String(number),
            "Text": d.String(text), "Timestamp": d.String(time),
        }, signature="sv"), d.Array([], signature="(ssss)"), dbus_interface=MOCK)
        self.at(MODEM_PATH).EmitSignal(
            MESSAGING, "Added", "ob",
            d.Array([d.ObjectPath(path), d.Boolean(received)], signature="v"),
            dbus_interface=MOCK)

    def sends(self):
        """The modem takes messages to send. Their references count from 1. One to a number that
        ends in 99 fails. The report on one that asks for it comes before Send has answered,
        unless its text has "later" in it."""
        send = f'''
modem = objects["{MODEM_PATH}"]
number = str(self.props["{SMS}"]["Number"])
if number.endswith("99"):
    raise dbus.exceptions.DBusException(
        "not to " + number, name="org.freedesktop.ModemManager1.Error.Core.Failed")
if self.props["{SMS}"]["DeliveryReportRequest"] and "later" not in self.props["{SMS}"]["Text"]:
    ref = self.props["{SMS}"]["MessageReference"]
    path = "{ROOT}/SMS/" + str(1000 + int(ref))
    modem.AddObject(path, "{SMS}", {{
        "State": dbus.UInt32(3), "PduType": dbus.UInt32(3), "Number": number, "Text": "",
        "MessageReference": ref, "DeliveryState": dbus.UInt32(0),
        "Timestamp": "{SENT_AT}", "DischargeTimestamp": "{SENT_AT}"}}, [])
    modem.EmitSignal("{MESSAGING}", "Added", "ob", [dbus.ObjectPath(path), True])
'''
        create = f'''
self.sent = getattr(self, "sent", 0) + 1
ret = dbus.ObjectPath("{ROOT}/SMS/" + str(500 + self.sent))
self.AddObject(ret, "{SMS}", {{
    "Number": args[0]["number"], "Text": args[0]["text"],
    "DeliveryReportRequest": dbus.Boolean(args[0].get("delivery-report-request", False)),
    "MessageReference": dbus.UInt32(self.sent)}}, [("Send", "", "", {send!r})])
'''
        modem = self.at(MODEM_PATH)
        modem.AddMethod(MESSAGING, "Create", "a{sv}", "o", create, dbus_interface=MOCK)
        modem.AddMethod(MESSAGING, "Delete", "o", "", "self.RemoveObject(args[0])",
                        dbus_interface=MOCK)

    def created(self):
        """What each message was made with, as [{property: value}], and how many were deleted."""
        calls = self.at(MODEM_PATH).GetCalls(dbus_interface=MOCK)
        return ([{str(k): v for k, v in c[2][0].items()} for c in calls if c[1] == "Create"],
                sum(c[1] == "Delete" for c in calls))

    def report(self, n, number, reference, state):
        """The network's report on the sent message `reference`."""
        d = self.dbus
        path = f"{ROOT}/SMS/{n}"
        self.at(ROOT).AddObject(path, SMS, d.Dictionary({
            "State": d.UInt32(3), "PduType": d.UInt32(3), "Number": d.String(number),
            "Text": d.String(""), "MessageReference": d.UInt32(reference),
            "DeliveryState": d.UInt32(state), "Timestamp": d.String(SENT_AT),
            "DischargeTimestamp": d.String(SENT_AT),
        }, signature="sv"), d.Array([], signature="(ssss)"), dbus_interface=MOCK)
        self.at(MODEM_PATH).EmitSignal(
            MESSAGING, "Added", "ob",
            d.Array([d.ObjectPath(path), d.Boolean(True)], signature="v"), dbus_interface=MOCK)

    def holds(self):
        """The modem lists the messages it holds."""
        self.at(MODEM_PATH).AddMethod(
            MESSAGING, "List", "", "ao",
            'ret = dbus.Array([dbus.ObjectPath(p) for p in sorted(objects) if "/SMS/" in p],'
            ' signature="o")', dbus_interface=MOCK)

    def sms_whole(self, n, text):
        """The rest of message `n` has come."""
        d = self.dbus
        self.at(f"{ROOT}/SMS/{n}").UpdateProperties(
            SMS, d.Dictionary({"Text": d.String(text), "State": d.UInt32(3)}, signature="sv"),
            dbus_interface=MOCK)


# The steps run_modem_app_test.py takes too.
def locked(mock):
    mock.plug_in(state=2, lock=2)


def register(mock):
    d = mock.dbus
    mock.modem(State=d.Int32(8), UnlockRequired=d.UInt32(1), AccessTechnologies=d.UInt32(1 << 14))
    mock.network(RegistrationState=d.UInt32(1), OperatorCode=d.String("00101"),
                 OperatorName=d.String("Home"))
    mock.signal(70)


def roam(mock):
    d = mock.dbus
    mock.network(RegistrationState=d.UInt32(5), OperatorCode=d.String("20201"),
                 OperatorName=d.String("Away"))
    mock.modem(AccessTechnologies=d.UInt32(1 << 5))


def main():
    if len(sys.argv) != 2:
        sys.stderr.write("usage: run_modem_test.py <acl-modem-probe>\n")
        return 2
    try:
        import dbus
        import dbusmock  # noqa: F401
    except ImportError as e:
        return skip(f"{e.name} (python-dbusmock) not found")

    work = tempfile.mkdtemp(prefix="a4l-modem-")
    daemon = probe = mock = None
    try:
        daemon, address = start_bus(work)
        if daemon is None:
            return skip(address)
        env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=address,
                   DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent")
        env.pop("ACL_MODEM_BACKEND", None)
        bus = dbus.bus.BusConnection(address)
        u32, i32, text = dbus.UInt32, dbus.Int32, dbus.String
        mock = Mock(dbus, bus, env)

        log = open(os.path.join(work, "probe.log"), "w+")
        probe = subprocess.Popen([sys.argv[1], "100"], env=env, stdout=subprocess.PIPE,
                                 stderr=log, text=True, start_new_session=True)
        told, everything = queue.Queue(), []

        def read():
            for ln in probe.stdout:
                everything.append(ln)
                told.put(ln.strip())
        threading.Thread(target=read, daemon=True).start()

        def expect(step, want):
            """The wanted line comes; ones on the way there may come before it."""
            seen, end = [], time.monotonic() + 10
            while time.monotonic() < end:
                try:
                    seen.append(told.get(timeout=0.1))
                except queue.Empty:
                    continue
                if seen[-1] == want:
                    sys.stdout.write(f"ok: {step}\n")
                    return True
            sys.stderr.write(f"FAIL: {step}\n  wanted: {want}\n  told:\n    "
                             + "\n    ".join(seen) + "\n")
            return False

        def lost():
            mock.modem(State=i32(7), AccessTechnologies=u32(0))
            mock.network(RegistrationState=u32(2), OperatorCode=text(""), OperatorName=text(""))

        def restart():
            nonlocal mock
            mock = Mock(dbus, bus, env)
            mock.plug_in(state=7, lock=1)

        at_home = line(5, 0, 0, 13, 70, "00101/Home")

        def on_call(call):
            return line(5, 0, 0, 13, 20, "00101/Home", data=2, call=call)

        steps = [
            ("ModemManager is used", lambda: None, "MODEM: backend modemmanager"),
            ("no modem", lambda: None, ABSENT),
            ("a SIM that wants its PIN", lambda: locked(mock), line(2, 1, 0, 0, 0, "/")),
            ("on the home network", lambda: register(mock), at_home),
            ("a weaker signal", lambda: mock.signal(20), line(5, 0, 0, 13, 20, "00101/Home")),
            ("a data connection", lambda: mock.modem(State=i32(11)),
             line(5, 0, 0, 13, 20, "00101/Home", data=2)),
            ("a call that rings", lambda: mock.call(1, CALLER, 3), on_call(1)),
            ("answered", lambda: mock.call_state(1, 4), on_call(2)),
            ("another waits", lambda: mock.call(2, CALLER, 6), on_call(1)),
            ("the other gave up", lambda: mock.call_gone(2), on_call(2)),
            ("hung up", lambda: mock.call_state(1, 7), on_call(0)),
            ("one that is made", lambda: (mock.call_gone(1), mock.call(3, CALLER, 1, 2)),
             on_call(2)),
            ("over", lambda: mock.call_gone(3), on_call(0)),
            ("roaming, on 3G", lambda: roam(mock), line(5, 0, 1, 3, 20, "20201/Away", data=2)),
            ("out of reach", lost, line(5, 1, 0, 0, 0, "/")),
            ("unplugged", lambda: mock.unplug(), ABSENT),
            ("plugged in again", lambda: mock.plug_in(state=7, lock=1), line(5, 1, 0, 0, 0, "/")),
            ("ModemManager stopped", lambda: stop(mock.proc), ABSENT),
            ("ModemManager started again", restart, line(5, 1, 0, 0, 0, "/")),
        ]
        for step, act, want in steps:
            act()
            if not expect(step, want):
                return 1
        stop(probe)
        log.seek(0)
        said = "".join(everything) + log.read()
        log.close()
        if IMSI in said or ICCID in said or CALLER in said:
            sys.stderr.write("FAIL: the SIM's identity or a caller's number was printed\n")
            return 1
        sys.stdout.write("OK: the modem's state follows ModemManager\n")
        return 0
    finally:
        for proc in (probe, mock.proc if mock else None, daemon):
            stop(proc)
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
