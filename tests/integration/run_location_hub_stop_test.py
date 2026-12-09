# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness, after run_location_auto_test.py. No GPL-3.0 sources.
#
# Stopping the location hub while fixes arrive must neither hang nor crash. The GeoClue2
# source's stop() waits for its D-Bus loop thread, and a fix being delivered on that thread
# waits for the hub's lock. A late LocationUpdated could also make a Location proxy after
# stop() had cleared it, and that proxy outlived the connection and crashed the exit. With a
# stand-in GeoClue2 (geoclue_stub_main.cpp) signalling every 2 ms on a private bus standing
# in for the system bus, acl-location-probe takes 20 fixes (more arrive before it stops) and
# stops the hub, forty times over. Each run must end, with exit code 0, within its limit.
# Exits 77 (skip) without dbus-daemon.
#
# Usage: run_location_hub_stop_test.py <acl-location-probe> <acl-geoclue-stub>
import re
import shutil
import subprocess
import sys
import tempfile

RUNS = 40  # the crash came about once in sixty runs; forty runs take about ten seconds
LIMIT_S = 15  # a run: 20 fixes come in well under a second; a hung stop never ends


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_location_hub_stop_test.py <acl-location-probe> "
                         "<acl-geoclue-stub>\n")
        return 2
    probe, stub = sys.argv[1], sys.argv[2]
    daemon = shutil.which("dbus-daemon")
    if daemon is None:
        sys.stdout.write("SKIP: dbus-daemon not installed\n")
        return 77
    problems = []
    with tempfile.TemporaryDirectory(prefix="a4l-hs-") as d:
        bus = subprocess.Popen([daemon, "--session", "--nofork", "--print-address=1",
                                f"--address=unix:path={d}/bus"], stdout=subprocess.PIPE, text=True)
        procs = [bus]
        try:
            env = {"PATH": "/usr/bin:/bin", "DBUS_SYSTEM_BUS_ADDRESS": bus.stdout.readline().strip()}
            gc = subprocess.Popen([stub], env=dict(env, ACL_GEOCLUE_STUB_INTERVAL_MS="2"),
                                  stdout=subprocess.PIPE, text=True)
            procs.append(gc)
            if gc.stdout.readline().strip() != "STUB: ready":
                problems.append("the stand-in GeoClue2 did not start")
            else:
                for i in range(RUNS):
                    try:
                        r = subprocess.run([probe, "20", "10"], env=dict(env, ACL_LOCATION="geoclue"),
                                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                           text=True, timeout=LIMIT_S)
                    except subprocess.TimeoutExpired as e:
                        out = e.output.decode(errors="replace") if isinstance(e.output, bytes) \
                            else (e.output or "")
                        problems.append(f"run {i + 1}: the probe did not end in {LIMIT_S} s "
                                        f"(the hub's stop hung)\n" + out[-1500:])
                        break
                    if r.returncode != 0:
                        problems.append(f"run {i + 1}: the probe exited {r.returncode}:\n"
                                        + r.stdout[-1500:])
                        break
                    m = re.search(r"done \((\d+) fix\(es\)\)", r.stdout)
                    if m is None or int(m.group(1)) < 20:
                        problems.append(f"run {i + 1}: the probe did not take 20 fixes:\n"
                                        + r.stdout[-1500:])
                        break
        finally:
            for q in reversed(procs):
                q.terminate()
                q.wait(timeout=10)
    if problems:
        sys.stderr.write("FAIL:\n  " + "\n  ".join(problems) + "\n")
        return 1
    sys.stdout.write(f"OK: the hub stopped {RUNS} times while fixes arrived every 2 ms\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
