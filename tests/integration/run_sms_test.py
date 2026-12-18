# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; run_modem_test.py. No GPL-3.0 sources.
#
# svc/modem passes on each SMS the modem receives, once, when all of it has come.
# run_modem_test.py's pretend ModemManager announces one that is complete, one whose parts come
# one by one, a report on a sent message, one made on this host, one with no text, and a last
# complete one. acl-modem-probe is to tell of the first two and the last, by their lengths:
# neither a number nor a text may be in what it prints or logs.
#
# Exits 77 (skip) without dbus-daemon or python-dbusmock.
#
# Usage: run_sms_test.py <acl-modem-probe>
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_modem_test import Mock
from run_notify_test import skip, start_bus, stop

WHEN = "2026-12-17T21:30:05-08"
FROM, TEXT = "+15555550100", "a text nobody else may see"


def told(number, text):
    return f"SMS: number {len(number)} bytes, text {len(text.encode())} bytes, time {WHEN}"


def main():
    if len(sys.argv) != 2:
        sys.stderr.write("usage: run_sms_test.py <acl-modem-probe>\n")
        return 2
    try:
        import dbus
        import dbusmock  # noqa: F401
    except ImportError as e:
        return skip(f"{e.name} (python-dbusmock) not found")
    work = tempfile.mkdtemp(prefix="a4l-sms-")
    daemon = probe = mock = None
    path = os.path.join(work, "probe.log")
    try:
        daemon, address = start_bus(work)
        if daemon is None:
            return skip(address)
        env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=address,
                   DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent")
        env.pop("ACL_MODEM_BACKEND", None)
        mock = Mock(dbus, dbus.bus.BusConnection(address), env)
        mock.plug_in(state=8, lock=1, registration=1)
        with open(path, "wb") as log:
            probe = subprocess.Popen([sys.argv[1], "60", "sms"], env=env, stdout=log,
                                     stderr=subprocess.STDOUT, start_new_session=True)

        def said():
            with open(path, errors="replace") as fh:
                return fh.read()

        def wait(text, limit=10):
            end = time.monotonic() + limit
            while time.monotonic() < end:
                if text in said():
                    return True
                time.sleep(0.05)
            sys.stderr.write(f"FAIL: not seen: {text}\n{said()}\n")
            return False

        # The state is printed just before messages are asked for.
        if not wait("MODEM: present=1"):
            return 1
        time.sleep(0.3)
        mock.sms(1, FROM, TEXT, WHEN)
        mock.sms(2, FROM, "half", WHEN, state=2)
        mock.sms(3, FROM, TEXT + "3", WHEN, kind=3)
        mock.sms(4, FROM, TEXT + "44", WHEN, received=False)
        mock.sms(5, FROM, "", WHEN)
        mock.sms_whole(2, "half and the rest")
        mock.sms(6, "a name", TEXT + " at last", WHEN)
        want = [told(FROM, TEXT), told(FROM, "half and the rest"),
                told("a name", TEXT + " at last")]
        if not wait(want[-1]):
            return 1
        stop(probe)
        out = said()
        got = [ln for ln in out.splitlines() if ln.startswith("SMS: ")]
        if got != want:
            sys.stderr.write("FAIL: told\n  " + "\n  ".join(got) + "\nwanted\n  "
                             + "\n  ".join(want) + "\n")
            return 1
        if any(private in out for private in (FROM, TEXT, "a name", "half")):
            sys.stderr.write("FAIL: a message was printed\n")
            return 1
        sys.stdout.write("OK: each received SMS is passed on once, when it is complete\n")
        return 0
    finally:
        for proc in (probe, mock.proc if mock else None, daemon):
            stop(proc)
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
