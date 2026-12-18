# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; run_modem_test.py. No GPL-3.0 sources.
#
# svc/modem sends SMS and matches the network's reports to them. run_modem_test.py's pretend
# ModemManager takes the messages that acl-modem-probe sends: one whose report comes before the
# send has returned, one whose report comes later, after others that are on none of them and one
# that says the network still tries, and, to another number, one that fails. Each message is
# deleted from ModemManager afterwards. Neither a number nor a text may be in what is logged.
#
# Exits 77 (skip) without dbus-daemon or python-dbusmock.
#
# Usage: run_sms_send_test.py <acl-modem-probe>
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_modem_test import Mock
from run_notify_test import skip, start_bus, stop

TO, FAILS = "+15555550100", "+15555550199"
TEXTS = ["a plain one", "reported later \U0001F600"]


def main():
    if len(sys.argv) != 2:
        sys.stderr.write("usage: run_sms_send_test.py <acl-modem-probe>\n")
        return 2
    try:
        import dbus
        import dbusmock  # noqa: F401
    except ImportError as e:
        return skip(f"{e.name} (python-dbusmock) not found")
    work = tempfile.mkdtemp(prefix="a4l-sms-send-")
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
        mock.sends()
        env["ACL_MODEM_PROBE_SEND"] = "1"  # on the private bus above

        def start(number, texts):
            with open(path, "wb") as log:
                return subprocess.Popen([sys.argv[1], "60", "send", number] + texts, env=env,
                                        stdout=log, stderr=subprocess.STDOUT,
                                        start_new_session=True)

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

        probe = start(TO, TEXTS)
        if not wait("SENT: id=2 result=0"):
            return 1
        mock.report(2001, TO, 77, 0)             # a reference that is none of these
        mock.report(2002, "+15555550122", 2, 0)  # another program's message to another number
        mock.report(2003, "5555550100", 2, 0x20)
        if not wait("REPORT: id=2 status=32"):
            return 1
        mock.report(2004, "5555550100", 2, 0x46)
        if not wait("REPORT: id=2 status=70"):
            return 1
        mock.report(2005, "5555550100", 2, 0)    # after the last one
        time.sleep(0.5)
        stop(probe)
        out = said()
        got = sorted(ln for ln in out.splitlines() if ln.startswith(("SENT: ", "REPORT: ")))
        want = ["REPORT: id=1 status=0", "REPORT: id=2 status=32", "REPORT: id=2 status=70",
                "SENT: id=1 result=0", "SENT: id=2 result=0"]
        probe = start(FAILS, ["this one fails"])
        if not wait("SENT: id=1 result=1"):
            return 1
        out += said()
        made, deleted = mock.created()
        asked = [{"number": n, "text": t, "delivery-report-request": True}
                 for n, t in [(TO, t) for t in TEXTS] + [(FAILS, "this one fails")]]
        if got != want or made != asked or deleted != 3:
            sys.stderr.write(f"FAIL: told {got}\nmade {made}\ndeleted {deleted}\n")
            return 1
        if any(private in out for private in ("555555", "plain", "later", "fails")):
            sys.stderr.write(f"FAIL: a message was logged\n{out}\n")
            return 1
        sys.stdout.write("OK: SMS are sent once, and their reports matched to them\n")
        return 0
    finally:
        for proc in (probe, mock.proc if mock else None, daemon):
            stop(proc)
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
