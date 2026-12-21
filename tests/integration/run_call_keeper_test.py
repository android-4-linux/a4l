# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; run_modem_test.py; the freedesktop Desktop
# Notifications spec. No GPL-3.0 sources.
#
# `a4l call-keeper`, the process that makes an app's call, always leaves the user a way to end
# it, and never leaves a call behind. python-dbusmock plays ModemManager and the desktop's
# notifications on a private bus. The call ends by the notification's button, by the app's end
# (its pipe closes), by a signal, and by the other side; a notification that is cleared comes
# back; a call that does not end is tried again; one that cannot be started is said so. Where
# the session bus goes, as when the user logs out, the call ends; where the system bus goes for
# good, and with it every way to reach the call, the keeper ends. No call
# is made where the desktop has no buttons or no notifications, or where there is a call
# already. One that ModemManager does not allow is said to be that. Given "answer" for the
# number it answers the call that rings and keeps it the same way; with none that rings it
# does nothing. The number is not logged.
#
# Exits 77 (skip) without dbus-daemon or python-dbusmock.
#
# Usage: run_call_keeper_test.py <a4l>
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time

from run_modem_test import MOCK, Mock
from run_notify_test import skip, start_bus, stop

NOTIFY = "org.freedesktop.Notifications"
NOTIFY_PATH = "/org/freedesktop/Notifications"
TO, REFUSED, STUBBORN = "+15555550100", "+15555550199", "+15555550188"
NOT_ALLOWED, ANSWER = "+15555550177", "answer"
CALLING, NOT_MADE, NOT_YET = ("Calling " + TO, "The call was not made",
                              "The call could not be ended yet")


class Desktop:
    """The desktop's notifications, as python-dbusmock plays them."""

    def __init__(self, dbus, bus, env, buttons=True):
        self.dbus, self.bus = dbus, bus
        self.proc = subprocess.Popen(
            [sys.executable, "-m", "dbusmock", "--session", NOTIFY, NOTIFY_PATH, NOTIFY],
            env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            start_new_session=True)
        end = time.monotonic() + 20
        while not bus.name_has_owner(NOTIFY):
            if self.proc.poll() is not None or time.monotonic() > end:
                raise RuntimeError("python-dbusmock did not start")
            time.sleep(0.05)
        can = '["actions", "body"]' if buttons else '["body"]'
        for name, takes, gives, code in (
                ("GetCapabilities", "", "as", f"ret = {can}"),
                ("CloseNotification", "u", "", ""),
                ("Notify", "susssasa{sv}i", "u",
                 'self.last = getattr(self, "last", 0) + 1\nret = args[1] or self.last')):
            self.at().AddMethod(NOTIFY, name, takes, gives, code, dbus_interface=MOCK)

    def at(self):
        return self.bus.get_object(NOTIFY, NOTIFY_PATH, introspect=False)

    def shown(self):
        """(summary, buttons, urgency, timeout) of each Notify, and "closed"."""
        out = []
        for _, name, args in self.at().GetCalls(dbus_interface=MOCK):
            if name == "Notify":
                out.append((str(args[3]), [str(a) for a in args[5]],
                            int(args[6].get("urgency", 1)), int(args[7])))
            elif name == "CloseNotification":
                out.append("closed")
        return out

    def signal(self, name, kind, value):
        d = self.dbus
        self.at().EmitSignal(NOTIFY, name, "u" + kind, d.Array([d.UInt32(1), value],
                             signature="v"), dbus_interface=MOCK)

    def press(self):
        self.signal("ActionInvoked", "s", self.dbus.String("hangup"))

    def clear(self):
        self.signal("NotificationClosed", "u", self.dbus.UInt32(2))


def until(what, limit=10):
    end = time.monotonic() + limit
    while time.monotonic() < end:
        if what():
            return True
        time.sleep(0.05)
    return False


def main():
    if len(sys.argv) != 2:
        sys.stderr.write("usage: run_call_keeper_test.py <a4l>\n")
        return 2
    try:
        import dbus
        import dbusmock  # noqa: F401
    except ImportError as e:
        return skip(f"{e.name} (python-dbusmock) not found")
    work = tempfile.mkdtemp(prefix="a4l-call-keeper-")
    log_path = os.path.join(work, "keeper.log")

    def step(what, act, number=TO, status=0, desktop="buttons", before=lambda mock: None,
             buses=1):
        """One call on a bus of its own; `act` is given what it can do to it."""
        sub = tempfile.mkdtemp(dir=work)
        daemon, address = start_bus(sub)
        if daemon is None:
            raise RuntimeError(address)
        env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=address, DBUS_SESSION_BUS_ADDRESS=address)
        mock = shown = keeper = session = None
        try:
            if buses == 2:
                sub = tempfile.mkdtemp(dir=work)
                session, env["DBUS_SESSION_BUS_ADDRESS"] = start_bus(sub)
                if session is None:
                    raise RuntimeError(env["DBUS_SESSION_BUS_ADDRESS"])
            bus = dbus.bus.BusConnection(address)
            mock = Mock(dbus, bus, env)
            mock.daemon, mock.session = daemon, session
            mock.plug_in(state=8, lock=1, registration=1)
            mock.makes_calls()
            before(mock)
            if desktop != "none":
                shown = Desktop(dbus, bus if buses == 1 else dbus.bus.BusConnection(
                    env["DBUS_SESSION_BUS_ADDRESS"]), env, buttons=desktop == "buttons")
            with open(log_path, "ab") as log:
                keeper = subprocess.Popen([sys.argv[1], "call-keeper"], env=env, stderr=log,
                                          stdout=log, stdin=subprocess.PIPE,
                                          start_new_session=True)
            keeper.stdin.write(f"{number}\nExample\n".encode())
            keeper.stdin.flush()
            why = act(mock, shown, keeper)
            if why is None:
                try:
                    got = keeper.wait(timeout=15)
                    why = None if got == status else f"exit status {got}"
                except subprocess.TimeoutExpired:
                    why = "the keeper did not end"
            if why is None and act is not bus_goes and mock.made()[1] not in ([], [1]):  # 1: the one there before
                why = f"calls were left: {mock.made()[1]}"
            if why:
                sys.stderr.write(f"FAIL: {what}: {why}\n")
                if act not in (bus_goes, logs_out):
                    sys.stderr.write(f"  calls {mock.made()}\n  shown "
                                     f"{shown.shown() if shown else None}\n")
                with open(log_path, errors="replace") as fh:
                    sys.stderr.write(fh.read()[-1500:])
                return False
            sys.stdout.write(f"ok: {what}\n")
            return True
        finally:
            for proc in (keeper, shown.proc if shown else None, mock.proc if mock else None,
                         session, daemon):
                stop(proc)

    button = (CALLING, ["hangup", "Hang up"], 2, 0)

    def made(mock, shown):
        if not until(lambda: mock.made() == ([TO], [101])):
            return "no call was made"
        if shown.shown() != [button]:
            return "its notification is not as it should be"
        mock.call_state(101, 4)
        return None

    def ends(how):
        def act(mock, shown, keeper):
            why = made(mock, shown)
            if why:
                return why
            how(mock, shown, keeper)
            if not until(lambda: shown.shown() == [button, "closed"]):
                return "the notification was not closed once"
            return None
        return act

    def cleared(mock, shown, keeper):
        why = made(mock, shown)
        if why:
            return why
        shown.clear()
        if not until(lambda: shown.shown() == [button, button]):
            return "the notification did not come back"
        shown.press()
        return None

    def stubborn(mock, shown, keeper):
        if not until(lambda: mock.made()[1] == [101]):
            return "no call was made"
        shown.press()
        if not until(lambda: any(s[0] == NOT_YET for s in shown.shown())):
            return "the user is not told"
        return None

    def refused(mock, shown, keeper):
        keeper.wait(timeout=15)
        return None if [s[0] for s in shown.shown()] == ["Calling " + REFUSED, NOT_MADE] \
            else "the user is not told"

    def not_allowed(mock, shown, keeper):
        keeper.wait(timeout=15)
        got = [s[0] for s in shown.shown()]
        return None if got == ["Calling " + NOT_ALLOWED, "The call was not allowed: this "
                               "session may not use the phone"] else f"the user is told {got}"

    talking = ("In a call", ["hangup", "Hang up"], 2, 0)

    def rings(mock):
        if mock:
            mock.call(1, TO, 3, answerable=True)

    def answered(how):
        def act(mock, shown, keeper):
            if not until(lambda: mock.state_of(1) == 4):
                return "the call was not answered"
            if mock.made()[0] != []:
                return "a call was made"
            if shown.shown() != [talking]:
                return f"its notification is not as it should be: {shown.shown()}"
            how(mock, shown, keeper)
            if not until(lambda: shown.shown() == [talking, "closed"]):
                return "the notification was not closed once"
            return None
        return act

    def nothing(mock, shown, keeper):
        keeper.wait(timeout=15)
        return None if mock.made()[0] == [] else "a call was made"

    def bus_goes(mock, shown, keeper):
        why = made(mock, shown)
        if why:
            return why
        stop(mock.daemon)
        return None

    def logs_out(mock, shown, keeper):
        why = made(mock, shown)
        if why:
            return why
        stop(mock.session)
        return None if until(lambda: mock.made()[1] == []) else "the call went on"

    def busy(mock):
        if mock:
            mock.call(1, TO, 4)

    try:
        daemon, why = start_bus(work)
        if daemon is None:
            return skip(why)
        stop(daemon)
        ok = (step("ended by the button", ends(lambda m, s, k: s.press()))
              and step("ended with the app", ends(lambda m, s, k: k.stdin.close()))
              and step("ended by a signal", ends(lambda m, s, k: k.send_signal(signal.SIGTERM)))
              and step("ended by the other side", ends(lambda m, s, k: m.call_state(101, 7)))
              and step("its notification is cleared", cleared)
              and step("one that does not end at once", stubborn, STUBBORN)
              and step("one that cannot be started", refused, REFUSED, 1)
              and step("a desktop without buttons", nothing, status=1, desktop="plain")
              and step("no notifications", nothing, status=1, desktop="none")
              and step("the user logs out", logs_out, buses=2)
              and step("the bus goes away", bus_goes)
              and step("a call already", nothing, status=1, before=busy)
              and step("one that is not allowed", not_allowed, NOT_ALLOWED, 1)
              and step("one that rings is answered, then ended by the button",
                       answered(lambda m, s, k: s.press()), ANSWER, before=rings)
              and step("an answered one ends with the app",
                       answered(lambda m, s, k: k.stdin.close()), ANSWER, before=rings)
              and step("an answered one ended by the other side",
                       answered(lambda m, s, k: m.call_state(1, 7)), ANSWER, before=rings)
              and step("to answer with none that rings", nothing, ANSWER, 1)
              and step("to answer beside a call", nothing, ANSWER, 1, before=busy))
        if not ok:
            return 1
        with open(log_path, errors="replace") as fh:
            if "555555" in fh.read():
                sys.stderr.write("FAIL: a number was logged\n")
                return 1
        sys.stdout.write("OK: a call can always be ended, and none is left behind\n")
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
