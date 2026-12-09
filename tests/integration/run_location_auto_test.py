# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness. No GPL-3.0 sources.
#
# The auto location source changing over between gpsd and GeoClue2, through
# acl-location-probe, with a stand-in gpsd and a stand-in GeoClue2 (geoclue_stub_main.cpp) on a
# private bus standing in for the system bus. gpsd gives a fix a second for 4 s, is silent for
# 8 s, then gives fixes again; GeoClue2 gives one every 500 ms throughout. auto must deliver:
#   - gpsd's fixes, and none of GeoClue2's, while gpsd gives them;
#   - GeoClue2's once gpsd has been silent for 5 s, and not before;
#   - gpsd's again, and none of GeoClue2's, once gpsd gives fixes again;
# and say so in its log both times. Exits 77 (skip) without dbus-daemon.
#
# Usage: run_location_auto_test.py <acl-location-probe> <acl-geoclue-stub>
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

FIX = re.compile(r"^fix #\d+: lat=([-\d.]+) lon=([-\d.]+) ")
GPSD_FIX = (b'{"class":"TPV","device":"/dev/ttyACM0","mode":2,"lat":48.1173,"lon":11.5167,'
            b'"eph":5.0}\n')
SPEAK, SILENT = 4.0, 8.0  # gpsd's schedule, from its connection
RUN = 18


class Gpsd:
    """A stand-in gpsd: a fix a second for SPEAK s, nothing for SILENT s, then fixes again."""

    def __init__(self):
        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(1)
        self.listener.settimeout(15)
        self.port = self.listener.getsockname()[1]
        self.done = threading.Event()
        self.connected = None
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        try:
            conn, _ = self.listener.accept()
            self.connected = time.monotonic()
            conn.settimeout(10)
            conn.recv(256)  # ?WATCH
            while not self.done.is_set():
                t = time.monotonic() - self.connected
                if not SPEAK <= t < SPEAK + SILENT:
                    conn.sendall(GPSD_FIX)
                self.done.wait(1)
            conn.close()
        except OSError:
            pass


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_location_auto_test.py <acl-location-probe> <acl-geoclue-stub>\n")
        return 2
    probe, stub = sys.argv[1], sys.argv[2]
    daemon = shutil.which("dbus-daemon")
    if daemon is None:
        sys.stdout.write("SKIP: dbus-daemon not installed\n")
        return 77
    problems = []
    with tempfile.TemporaryDirectory(prefix="a4l-auto-") as d:
        bus = subprocess.Popen([daemon, "--session", "--nofork", "--print-address=1",
                                f"--address=unix:path={d}/bus"], stdout=subprocess.PIPE, text=True)
        procs = [bus]
        try:
            address = bus.stdout.readline().strip()
            env = {"PATH": "/usr/bin:/bin", "DBUS_SYSTEM_BUS_ADDRESS": address}
            gc = subprocess.Popen([stub], env=env, stdout=subprocess.PIPE, text=True)
            procs.append(gc)
            if gc.stdout.readline().strip() != "STUB: ready":
                problems.append("the stand-in GeoClue2 did not start")
                raise RuntimeError
            gpsd = Gpsd()
            p = subprocess.Popen([probe, "1000", str(RUN)], stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE, text=True,
                                 env=dict(env, ACL_GPSD=f"127.0.0.1:{gpsd.port}"))
            procs.append(p)
            got = []  # (seconds since gpsd's connection, "gpsd" | "geoclue")
            for ln in p.stdout:
                m = FIX.match(ln)
                if m and gpsd.connected is not None:
                    who = "geoclue" if abs(float(m.group(1)) - 10.0) < 1 else "gpsd"
                    got.append((time.monotonic() - gpsd.connected, who))
            err = p.stderr.read()
            p.wait(timeout=30)
            gpsd.done.set()

            def where(lo, hi):
                return {w for t, w in got if lo <= t < hi}

            # Slack of 1.5 s around each change: gpsd's last fix comes up to a second before
            # SPEAK, and the probe's start is not its connection.
            gone = SPEAK + SILENT
            if where(0, SPEAK - 0.5) != {"gpsd"}:
                problems.append(f"while gpsd gave fixes: {where(0, SPEAK - 0.5) or 'nothing'}")
            if "geoclue" in where(0, SPEAK - 1 + 5 - 1.5):
                problems.append("GeoClue2's fixes before gpsd had been silent 5 s")
            if where(SPEAK + 5 + 1.5, gone) != {"geoclue"}:
                problems.append(f"during gpsd's silence: {where(SPEAK + 5 + 1.5, gone) or 'nothing'}")
            if where(gone + 1.5, RUN) != {"gpsd"}:
                problems.append(f"after gpsd came back: {where(gone + 1.5, RUN) or 'nothing'}")
            gap = re.search(r"auto: no fix from gpsd for (\d+) ms; using geoclue2", err)
            if gap is None:
                problems.append("no log line for the change to GeoClue2 after gpsd's silence")
            elif not 5000 <= int(gap.group(1)) < 7000:
                problems.append(f"the change to GeoClue2 says {gap.group(1)} ms of silence "
                                "(expected 5 to 7 s)")
            if "auto: gpsd has a fix again" not in err:
                problems.append("no log line for the change back to gpsd")
            if problems:
                problems.append("fixes: " + " ".join(f"{t:.1f}:{w}" for t, w in got))
                problems.append("log:\n" + err[-3000:])
        except RuntimeError:
            pass
        finally:
            for q in reversed(procs):
                q.terminate()
                try:
                    q.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    q.kill()
    if problems:
        sys.stderr.write("FAIL:\n  " + "\n  ".join(problems) + "\n")
        return 1
    sys.stdout.write("OK: auto gives gpsd's fixes, GeoClue2's after 5 s of gpsd's silence, and "
                     "gpsd's again when it is back\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
