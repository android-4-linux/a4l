# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness, after run_net_timeout_test.py. No GPL-3.0 sources.
#
# A GeoClue2 that never answers must not hold up the app that asks for a location. GeoClue 2.7
# behaves so on a board with no desktop: it holds Manager.GetClient until a location agent
# registers. With a stand-in that owns the name and answers nothing (geoclue_stub_main.cpp
# --silent) on a private bus standing in for the system bus, the location hub must start at
# once, under ACL_LOCATION=geoclue and under auto. The GeoClue setup must give up at a4l's 5 s
# call timeout, not sd-bus's default 25 s, and say which call failed. The geoclue run stops the
# hub while GetClient is still waiting, so its exit also shows stop() is bounded by that
# timeout. Exits 77 (skip) without dbus-daemon.
#
# Usage: run_location_geoclue_timeout_test.py <acl-location-probe> <acl-geoclue-stub>
import shutil
import socket
import subprocess
import sys
import tempfile
import time

START_LIMIT_S = 1.0  # to the probe's "source=" line: the hub's start()
EXIT_LIMIT_S = 12.0  # the whole probe: its window, then stop() waiting for the 5 s timeout


def closed_port() -> int:
    """A local port nothing listens on, for a gpsd that is not there."""
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def run(probe, env, args, problems, label):
    start = time.monotonic()
    p = subprocess.Popen([probe, *args], env=env, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, text=True)
    started = None
    out = []
    for ln in p.stdout:
        out.append(ln)
        if started is None and ln.startswith("source="):
            started = time.monotonic() - start
    p.wait(timeout=120)
    took = time.monotonic() - start
    text = "".join(out)
    before = len(problems)
    if started is None:
        problems.append(f"{label}: the probe did not print its source line")
    elif started > START_LIMIT_S:
        problems.append(f"{label}: the hub took {started:.1f} s to start "
                        f"(limit {START_LIMIT_S:.0f} s)")
    if "GeoClue2 GetClient failed" not in text or "Timeout" not in text:
        problems.append(f"{label}: no GetClient timeout was logged")
    if took > EXIT_LIMIT_S:
        problems.append(f"{label}: the probe took {took:.1f} s (limit {EXIT_LIMIT_S:.0f} s)")
    if len(problems) > before:
        problems.append(f"{label} output:\n" + text[-2000:])
    return started, took


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write(
            "usage: run_location_geoclue_timeout_test.py <acl-location-probe> <acl-geoclue-stub>\n")
        return 2
    probe, stub = sys.argv[1], sys.argv[2]
    daemon = shutil.which("dbus-daemon")
    if daemon is None:
        sys.stdout.write("SKIP: dbus-daemon not installed\n")
        return 77
    problems = []
    results = []
    with tempfile.TemporaryDirectory(prefix="a4l-gc-") as d:
        bus = subprocess.Popen([daemon, "--session", "--nofork", "--print-address=1",
                                f"--address=unix:path={d}/bus"], stdout=subprocess.PIPE, text=True)
        procs = [bus]
        try:
            env = {"PATH": "/usr/bin:/bin", "DBUS_SYSTEM_BUS_ADDRESS": bus.stdout.readline().strip()}
            gc = subprocess.Popen([stub, "--silent"], env=env, stdout=subprocess.PIPE, text=True)
            procs.append(gc)
            if gc.stdout.readline().strip() != "STUB: ready":
                problems.append("the stand-in GeoClue2 did not start")
            else:
                # geoclue: stopped after 2 s, while GetClient still waits.
                results.append(("geoclue", *run(probe, dict(env, ACL_LOCATION="geoclue"),
                                                ["1", "2"], problems, "geoclue")))
                # auto: gpsd absent; the window outlasts the timeout.
                results.append(("auto", *run(probe, dict(env, ACL_LOCATION="auto",
                                                         ACL_GPSD=f"127.0.0.1:{closed_port()}"),
                                             ["1", "7"], problems, "auto")))
        finally:
            for q in reversed(procs):
                q.terminate()
                q.wait(timeout=10)
    if problems:
        sys.stderr.write("FAIL:\n  " + "\n  ".join(problems) + "\n")
        return 1
    sys.stdout.write("OK: a GeoClue2 that does not answer: " + "; ".join(
        f"{n} starts in {s:.2f} s, exits at {t:.1f} s" for n, s, t in results) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
